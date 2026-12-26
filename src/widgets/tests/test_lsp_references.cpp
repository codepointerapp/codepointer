/**
 * \file test_lsp_references.cpp
 * \brief Tests for the source lines displayed in the references sidebar
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QListView>
#include <QTemporaryDir>
#include <QTest>

#include "GlobalCommands.hpp"
#include "plugins/LSP/LspReferencesWidget.hpp"

class TestLspReferences : public QObject {
    Q_OBJECT

    QTemporaryDir dir;

    static QVariant location(const QString &fileName, int line, int column = 1) {
        return QVariantHash{{GlobalArguments::FileName, fileName},
                            {GlobalArguments::LineNumber, line},
                            {GlobalArguments::ColumnNumber, column}};
    }

    QString create(const QString &name, const QByteArray &content) {
        auto file = QFile(dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly)) {
            qFatal("Cannot create the test file");
        }
        file.write(content);
        return file.fileName();
    }

    static QStringList lines(const LspReferencesWidget &widget) {
        auto result = QStringList();
        auto model = widget.findChild<QListView *>()->model();
        for (auto row = 0; row < model->rowCount(); ++row) {
            result.append(model->index(row, 0).data(LspReferencesWidget::LineTextRole).toString());
        }
        return result;
    }

  private slots:
    void displaysTheLines() {
        auto first = create("first.cpp", "int a;\r\n\tint\tb;\r\n    // \xd7\x90\r\nlast");
        auto second = create("second.cpp", "one\ntwo\n");
        auto rows = QVariantList{
            location(first, 1),  location(first, 2),  location(first, 3),
            location(first, 4),  location(first, 99), location(dir.filePath("missing.cpp"), 1),
            location(second, 2), location(second, 1),
        };
        auto widget = LspReferencesWidget();
        widget.setLineFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        widget.setResults("a", rows);
        QCOMPARE(lines(widget).size(), rows.size());
        // More than 5, so it has two updates
        QTRY_COMPARE(lines(widget),
                     QStringList({"int a;", "int b;", QString::fromUtf8("// \xd7\x90"), "last", "",
                                  "", "two", "one"}));
        // Two lines of text in each row
        auto list = widget.findChild<QListView *>();
        QVERIFY(list->sizeHintForRow(0) >= 2 * list->fontMetrics().height());
    }

    void findsTheSymbolInTheLine() {
        auto file = create("symbol.cpp", "\t  int name;\nname");
        auto rows = QVariantList{location(file, 1, 8), location(file, 2, 1)};
        auto widget = LspReferencesWidget();
        widget.setResults("name", rows);
        QTRY_COMPARE(lines(widget), QStringList({"int name;", "name"}));
        auto model = widget.findChild<QListView *>()->model();
        QCOMPARE(model->index(0, 0).data(LspReferencesWidget::SymbolStartRole).toInt(), 4);
        QCOMPARE(model->index(1, 0).data(LspReferencesWidget::SymbolStartRole).toInt(), 0);
    }

    void newResultsReplaceTheOldOnes() {
        auto big = create("big.cpp", QByteArray("old\n").repeated(5000));
        auto small = create("small.cpp", "new\n");
        auto rows = QVariantList();
        for (auto i = 1; i <= 5000; ++i) {
            rows.append(location(big, i));
        }
        auto widget = LspReferencesWidget();
        widget.setResults("old", rows);
        QTRY_COMPARE(lines(widget).first(), "old");
        widget.setResults("new", {location(small, 1), location(small, 1)});
        QTRY_COMPARE(lines(widget), QStringList({"new", "new"}));
        QTest::qWait(100);
        QCOMPARE(lines(widget), QStringList({"new", "new"}));

        // Closing while the lines are read
        widget.setResults("old", rows);
    }
};

QTEST_MAIN(TestLspReferences)
#include "test_lsp_references.moc"
