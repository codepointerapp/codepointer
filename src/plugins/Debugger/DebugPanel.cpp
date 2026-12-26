/**
 * \file DebugPanel.cpp
 * \brief Displays a debugging session: call stack, variables and output
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QComboBox>
#include <QFileInfo>
#include <QFontDatabase>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextEdit>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "AnsiToHTML.hpp"
#include "DapSession.hpp"
#include "DebugPanel.hpp"

static constexpr auto ReferenceRole = Qt::UserRole;
static constexpr auto CountRole = Qt::UserRole + 1;
static constexpr auto LoadedRole = Qt::UserRole + 2;

/// More than this is slow, and nobody reads it
static constexpr auto MaxChildren = 500;

DebugPanel::DebugPanel(QWidget *parent) : QSplitter(parent) {
    threads = new QComboBox;
    threads->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    stack = new QTreeWidget;
    stack->setHeaderLabels({tr("Function"), tr("Location")});
    stack->setRootIsDecorated(false);
    stack->setColumnWidth(0, 200);

    stackPanel = new QWidget;
    auto layout = new QVBoxLayout(stackPanel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(threads);
    layout->addWidget(stack);

    variables = new QTreeWidget;
    variables->setHeaderLabels({tr("Name"), tr("Value"), tr("Type")});
    variables->setColumnWidth(0, 160);
    variables->setColumnWidth(1, 160);

    output = new QTextEdit;
    output->setReadOnly(true);
    output->setLineWrapMode(QTextEdit::NoWrap);
    output->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    addWidget(stackPanel);
    addWidget(variables);
    addWidget(output);
    setSizes({300, 400, 300});
    setSession(nullptr);

    connect(threads, &QComboBox::activated, this, [this](int index) {
        if (session) {
            session->selectThread(threads->itemData(index).toLongLong());
        }
    });
    connect(stack, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        if (session && item) {
            session->selectFrame(stack->indexOfTopLevelItem(item));
        }
    });
    connect(variables, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *item) {
        expanded.insert(pathOf(item));
        loadChildren(item);
    });
    connect(variables, &QTreeWidget::itemCollapsed, this,
            [this](QTreeWidgetItem *item) { expanded.remove(pathOf(item)); });
}

void DebugPanel::setSession(DapSession *newSession) {
    if (session) {
        session->disconnect(this);
    }
    session = newSession;
    stackPanel->setVisible(session);
    variables->setVisible(session);
    ++variablesVersion;
    {
        auto blocker = QSignalBlocker(stack);
        stack->clear();
    }
    threads->clear();
    variables->clear();
    if (!session) {
        return;
    }

    connect(session, &DapSession::threadsChanged, this, &DebugPanel::showThreads);
    connect(session, &DapSession::framesChanged, this, &DebugPanel::showFrames);
    connect(session, &DapSession::frameSelected, this, &DebugPanel::showScopes);
    auto update = [this]() {
        // While the program runs, these are the values from the last time it stopped
        auto stopped = session->state() == DapSession::State::Stopped;
        stackPanel->setEnabled(stopped);
        variables->setEnabled(stopped);
    };
    connect(session, &DapSession::stateChanged, this, update);
    update();
}

void DebugPanel::clearOutput() { output->clear(); }

void DebugPanel::appendOutput(const QString &text, const QString &baseDirectory) {
    appendAnsiText(output, text, baseDirectory);
    auto scrollBar = output->verticalScrollBar();
    scrollBar->setValue(scrollBar->maximum());
}

void DebugPanel::showThreads() {
    threads->clear();
    for (auto const &thread : session->threads()) {
        auto name = QString::fromStdString(thread.name);
        threads->addItem(name.isEmpty() ? tr("Thread %1").arg(thread.id) : name,
                         qlonglong(thread.id));
    }
    threads->setCurrentIndex(threads->findData(qlonglong(session->currentThread())));
}

void DebugPanel::showFrames() {
    auto blocker = QSignalBlocker(stack);
    stack->clear();
    for (auto const &frame : session->frames()) {
        auto item = new QTreeWidgetItem(stack);
        item->setText(0, QString::fromStdString(frame.name));
        item->setToolTip(0, item->text(0));
        if (frame.source && frame.source->path) {
            auto path = QString::fromStdString(*frame.source->path);
            item->setText(1, QString("%1:%2").arg(QFileInfo(path).fileName()).arg(frame.line));
            item->setToolTip(1, QString("%1:%2").arg(path).arg(frame.line));
        }
    }
}

void DebugPanel::showScopes() {
    {
        auto blocker = QSignalBlocker(stack);
        stack->setCurrentItem(stack->topLevelItem(session->currentFrame()));
    }

    auto version = ++variablesVersion;
    session->requestScopes([this, version](const std::vector<dap::Scope> &scopes) {
        if (version != variablesVersion) {
            return;
        }
        variables->clear();
        for (auto const &scope : scopes) {
            auto item = new QTreeWidgetItem(variables);
            item->setText(0, QString::fromStdString(scope.name));
            item->setData(0, ReferenceRole, qlonglong(scope.variablesReference));
            item->setData(
                0, CountRole,
                qlonglong(scope.namedVariables.value_or(0) + scope.indexedVariables.value_or(0)));
            item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            item->setFirstColumnSpanned(true);
            auto hint = scope.presentationHint.value_or("");
            if (variables->topLevelItemCount() == 1 || hint == "arguments" || hint == "locals" ||
                expanded.contains(pathOf(item))) {
                item->setExpanded(true);
            }
        }
    });
}

void DebugPanel::loadChildren(QTreeWidgetItem *item) {
    if (!session || item->data(0, LoadedRole).toBool()) {
        return;
    }
    item->setData(0, LoadedRole, true);

    auto version = variablesVersion;
    auto reference = item->data(0, ReferenceRole).toLongLong();
    // gdb fails if this is more than what there is
    auto count = item->data(0, CountRole).toLongLong() > MaxChildren ? MaxChildren : 0;
    session->requestVariables(
        reference, count, [this, version, item](const std::vector<dap::Variable> &children) {
            if (version != variablesVersion) {
                return;
            }
            for (auto const &variable : children) {
                if (item->childCount() == MaxChildren) {
                    break;
                }
                addVariable(item, variable);
            }
            if (item->childCount() == MaxChildren) {
                new QTreeWidgetItem(item, {tr("(only the first %1)").arg(MaxChildren)});
            }
            if (item->childCount() == 0) {
                item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicator);
            }
        });
}

void DebugPanel::addVariable(QTreeWidgetItem *parent, const dap::Variable &variable) {
    auto item = new QTreeWidgetItem(parent);
    auto value = QString::fromStdString(variable.value);
    item->setText(0, QString::fromStdString(variable.name));
    item->setText(1, QString(value).replace('\n', ' '));
    item->setText(2, QString::fromStdString(variable.type.value_or("")));
    // As plain text, since values can have "<"
    item->setToolTip(1, "<span>" + value.left(1000).toHtmlEscaped() + "</span>");
    item->setToolTip(2, "<span>" + item->text(2).toHtmlEscaped() + "</span>");
    if (variable.variablesReference == 0) {
        return;
    }
    item->setData(0, ReferenceRole, qlonglong(variable.variablesReference));
    item->setData(
        0, CountRole,
        qlonglong(variable.namedVariables.value_or(0) + variable.indexedVariables.value_or(0)));
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    if (expanded.contains(pathOf(item))) {
        item->setExpanded(true);
    }
}

QString DebugPanel::pathOf(const QTreeWidgetItem *item) {
    auto path = item->text(0);
    while ((item = item->parent())) {
        path = item->text(0) + '\n' + path;
    }
    return path;
}
