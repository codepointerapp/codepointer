/**
 * \file LspReferencesWidget.cpp
 * \brief Implementation LspReferencesWidget
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPainter>
#include <QPalette>
#include <QPromise>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QVariant>
#include <QtConcurrent>

#include "GlobalCommands.hpp"
#include "LspReferencesWidget.hpp"

namespace {
/// Keeps a reference visible when the filter matches its "file:line" text or
/// its full path.
class ReferencesProxyModel : public QSortFilterProxyModel {
  public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

  protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override {
        const auto pattern = filterRegularExpression();
        if (pattern.pattern().isEmpty()) {
            return true;
        }
        const auto index = sourceModel()->index(sourceRow, 0, sourceParent);
        return pattern.match(index.data(Qt::DisplayRole).toString()).hasMatch() ||
               pattern.match(index.data(LspReferencesWidget::FileNameRole).toString()).hasMatch();
    }
};

/// Displays the source line below the "file:line" text, and marks the symbol in it.
class ReferencesDelegate : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QFont lineFont;
    QString symbol;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(option.fontMetrics.height() + QFontMetrics(lineFont).height() +
                       2 * Padding.height() + Gap);
        return size;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        // Only tints of the theme's colors. Themes do not agree on the color of selected text, but
        // the normal one is readable on all of these.
        auto tint = [&option](QPalette::ColorRole role, qreal alpha) {
            auto color = option.palette.color(role);
            color.setAlphaF(alpha);
            return color;
        };
        painter->save();
        painter->setClipRect(option.rect, Qt::IntersectClip);
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        auto const isSelected = option.state.testFlag(QStyle::State_Selected);
        if (isSelected || option.state.testFlag(QStyle::State_MouseOver)) {
            painter->setBrush(tint(QPalette::Highlight, isSelected ? 0.25 : 0.1));
            painter->drawRoundedRect(option.rect.adjusted(2, 1, -2, -1), 4, 4);
        }

        auto const rect = option.rect.adjusted(Padding.width(), Padding.height(), -Padding.width(),
                                               -Padding.height());
        auto const title = index.data(Qt::DisplayRole).toString();
        painter->setFont(option.font);
        painter->setPen(tint(QPalette::Text, 0.65));
        painter->drawText(rect, Qt::AlignLeft | Qt::AlignTop | Qt::TextSingleLine,
                          option.fontMetrics.elidedText(title, Qt::ElideMiddle, rect.width()));

        auto const metrics = QFontMetrics(lineFont);
        auto text = index.data(LspReferencesWidget::LineTextRole).toString();
        auto start = index.data(LspReferencesWidget::SymbolStartRole).toInt();
        auto const hasSymbol =
            !symbol.isEmpty() && start >= 0 && QStringView(text).mid(start).startsWith(symbol);
        // Skip the start of a long line, if the symbol would not be visible
        if (hasSymbol && start > VisibleBefore &&
            metrics.horizontalAdvance(text.left(start + symbol.size()) + Ellipsis) > rect.width()) {
            text = Ellipsis + text.mid(start - VisibleBefore);
            start = VisibleBefore + 1;
        }
        auto lineRect = rect;
        lineRect.setTop(rect.bottom() + 1 - metrics.height());
        if (hasSymbol) {
            auto mark = lineRect;
            mark.setLeft(lineRect.left() + metrics.horizontalAdvance(text.left(start)));
            mark.setWidth(metrics.horizontalAdvance(symbol));
            painter->setPen(Qt::NoPen);
            painter->setBrush(tint(QPalette::Highlight, 0.35));
            painter->drawRoundedRect(mark.adjusted(-1, 0, 1, 0) & lineRect.adjusted(-1, 0, 1, 0), 3,
                                     3);
        }
        painter->setFont(lineFont);
        painter->setPen(option.palette.color(QPalette::Text));
        painter->drawText(lineRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                          metrics.elidedText(text, Qt::ElideRight, lineRect.width()));
        painter->restore();
    }

  private:
    static constexpr auto Padding = QSize(8, 5);
    static constexpr auto Gap = 2;
    static constexpr auto Ellipsis = QChar(0x2026);
    /// How many characters are displayed before the symbol, when the start of the line is skipped
    static constexpr auto VisibleBefore = 8;
};

struct Location {
    QString fileName;
    int lineNumber = 0;
    int columnNumber = 0;
};

constexpr auto LinesPerUpdate = 5;

/// Runs in another thread.
void readLines(QPromise<QList<ReferenceLine>> &promise, const QList<Location> &locations) {
    auto fileName = QString();
    auto fileLines = QList<QByteArray>();
    auto lines = QList<ReferenceLine>();
    for (auto const &location : locations) {
        if (promise.isCanceled()) {
            return;
        }
        // The locations are grouped by file, so each one is read once
        if (location.fileName != fileName) {
            fileName = location.fileName;
            fileLines.clear();
            auto file = QFile(fileName);
            if (file.open(QIODevice::ReadOnly)) {
                fileLines = file.readAll().split('\n');
            }
        }
        auto const line = QString::fromUtf8(fileLines.value(location.lineNumber - 1));
        auto indentation = 0;
        while (indentation < line.size() && line[indentation].isSpace()) {
            ++indentation;
        }
        lines.append({line.trimmed().replace('\t', ' '), location.columnNumber - 1 - indentation});
        if (lines.size() == LinesPerUpdate) {
            promise.addResult(lines);
            lines.clear();
        }
    }
    if (!lines.isEmpty()) {
        promise.addResult(lines);
    }
}
} // namespace

LspReferencesWidget::LspReferencesWidget(QWidget *parent) : QWidget(parent) {
    symbolLabel = new QLabel(this);
    symbolLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    symbolLabel->setWordWrap(true);
    symbolLabel->setText(tr("References"));

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Filter references..."));
    m_filter->setClearButtonEnabled(true);

    m_model = new QStandardItemModel(this);
    m_proxy = new ReferencesProxyModel(this);
    m_proxy->setSourceModel(m_model);
    m_proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);

    list = new QListView(this);
    list->setModel(m_proxy);
    list->setMouseTracking(true);
    list->setItemDelegate(new ReferencesDelegate(list));
    // Double-click must open the reference, not start an in-place edit.
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);

    emptyLabel = new QLabel(tr("No references found"), this);
    emptyLabel->setAlignment(Qt::AlignCenter);
    emptyLabel->setWordWrap(true);

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(list);
    m_stack->addWidget(emptyLabel);
    m_stack->setCurrentIndex(1);

    summaryLabel = new QLabel(this);
    auto dim = palette().brush(QPalette::Disabled, QPalette::WindowText);
    summaryLabel->setStyleSheet(QStringLiteral("color: %1").arg(dim.color().name()));

    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->addWidget(symbolLabel);
    layout->addWidget(m_filter);
    layout->addWidget(m_stack, 1);
    layout->addWidget(summaryLabel);

    connect(list, &QListView::activated, this, [this](const QModelIndex &proxyIndex) {
        const auto index = m_proxy->mapToSource(proxyIndex);
        if (!index.isValid()) {
            return;
        }
        emit openLocation(index.data(FileNameRole).toString(), index.data(LineNumberRole).toInt(),
                          index.data(ColumnNumberRole).toInt());
    });

    connect(m_filter, &QLineEdit::textChanged, this, [this](const QString &text) {
        m_proxy->setFilterFixedString(text);
        updateEmptyState();
    });

    connect(&m_linesWatcher, &QFutureWatcher<QList<ReferenceLine>>::resultReadyAt, this,
            [this](int index) {
                auto row = index * LinesPerUpdate;
                for (auto const &line : m_linesWatcher.resultAt(index)) {
                    auto const item = m_model->item(row++);
                    item->setData(line.symbolStart, SymbolStartRole);
                    item->setData(line.text, LineTextRole);
                }
            });
}

LspReferencesWidget::~LspReferencesWidget() { m_linesWatcher.cancel(); }

void LspReferencesWidget::setResults(const QString &symbol, const QVariantList &rows) {
    symbolLabel->setText(tr("References to %1").arg(symbol));

    auto files = QSet<QString>();
    for (auto const &row : rows) {
        files.insert(row.toHash()[GlobalArguments::FileName].toString());
    }
    m_totalRows = static_cast<int>(rows.size());
    m_totalFiles = files.size();

    m_linesWatcher.cancel();
    auto const delegate = static_cast<ReferencesDelegate *>(list->itemDelegate());
    delegate->lineFont = m_lineFont;
    delegate->symbol = symbol;
    m_filter->clear();
    m_model->clear();
    for (auto const &row : rows) {
        auto const tag = row.toHash();
        auto const fileName = tag[GlobalArguments::FileName].toString();
        auto const lineNumber = tag[GlobalArguments::LineNumber].toInt();
        auto const columnNumber = tag[GlobalArguments::ColumnNumber].toInt();

        auto const item = new QStandardItem(
            QStringLiteral("%1:%2").arg(QFileInfo(fileName).fileName()).arg(lineNumber));
        item->setEditable(false);
        item->setToolTip(QDir::toNativeSeparators(fileName));
        item->setData(fileName, FileNameRole);
        item->setData(lineNumber, LineNumberRole);
        item->setData(columnNumber, ColumnNumberRole);
        m_model->appendRow(item);
    }

    loadLines();
    updateEmptyState();

    if (!m_dock) {
        return;
    }
    if (!rows.isEmpty()) {
        m_dock->show();
        m_dock->raise();
        if (m_proxy->rowCount() > 0) {
            list->setCurrentIndex(m_proxy->index(0, 0));
        }
        list->setFocus();
    }
}

void LspReferencesWidget::loadLines() {
    auto locations = QList<Location>();
    for (auto row = 0; row < m_model->rowCount(); ++row) {
        auto const item = m_model->item(row);
        locations.append({item->data(FileNameRole).toString(), item->data(LineNumberRole).toInt(),
                          item->data(ColumnNumberRole).toInt()});
    }
    m_linesWatcher.setFuture(QtConcurrent::run(readLines, locations));
}

void LspReferencesWidget::updateEmptyState() {
    auto const visible = m_proxy->rowCount();
    emptyLabel->setText(m_totalRows == 0 ? tr("No references found")
                                         : tr("No references match the filter"));
    m_stack->setCurrentIndex(visible == 0 ? 1 : 0);

    if (visible == m_totalRows) {
        summaryLabel->setText(tr("found %1 items in %2 files").arg(m_totalRows).arg(m_totalFiles));
    } else {
        summaryLabel->setText(tr("showing %1 of %2 items").arg(visible).arg(m_totalRows));
    }
}
