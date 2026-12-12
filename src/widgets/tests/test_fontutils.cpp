/*
 * SPDX-License-Identifier: MIT
 */

#include <QFont>
#include <QFontInfo>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QObject>
#include <QTest>
#include <QVersionNumber>

#include "fontutils.h"

// QFont::toString() gained a feature/variable-axis tail in Qt 6.11
// (19 fields for a plain font, e.g. "...,1,,0,0"); Qt <= 6.10 emits
// 16 fields (17 with a style name) and rejects 18+. fontFromString()
// has to read descriptions written by either side, under whichever
// Qt this test itself was built and runs with - see fontutils.h.
class TestFontUtils : public QObject {
    Q_OBJECT

    static QFont fallback() { return QFont(QStringLiteral("FallbackFamily"), 13); }

    static bool runtimeHasFeatureAxisTail() {
        return QLibraryInfo::version() >= QVersionNumber::fromString(QStringLiteral("6.11.0"));
    }

  private slots:
    void qt611PlainString() {
        // The shape that broke: written by Qt >= 6.11, read by <= 6.10.
        const auto font = fontFromString(
            QStringLiteral("monospace,9,-1,2,400,0,0,0,1,0,0,0,0,0,0,1,,0,0"), fallback());
        QCOMPARE(font.family(), QStringLiteral("monospace"));
        QCOMPARE(font.pointSize(), 9);
        QVERIFY(QFontInfo(font).fixedPitch());
    }

    void preQt611String() {
        const auto font = fontFromString(
            QStringLiteral("monospace,10,-1,5,400,0,0,0,1,0,0,0,0,0,0,1"), fallback());
        QCOMPARE(font.family(), QStringLiteral("monospace"));
        QCOMPARE(font.pointSize(), 10);
        QVERIFY(QFontInfo(font).fixedPitch());
    }

    void styledStringKeepsStyleName() {
        const auto font = fontFromString(
            QStringLiteral("Hack,11,-1,2,700,1,1,0,0,0,0,0,0,0,0,1,Bold Italic"), fallback());
        QCOMPARE(font.family(), QStringLiteral("Hack"));
        QCOMPARE(font.pointSize(), 11);
        QCOMPARE(font.weight(), QFont::Bold);
        QCOMPARE(font.styleName(), QStringLiteral("Bold Italic"));
    }

    void featureString() {
        // 6.11+ variable-length tail: feature count, features,
        // axis count, axes. Qt >= 6.11 keeps the features; earlier
        // Qt cannot represent them and keeps family/point size.
        const auto font = fontFromString(
            QStringLiteral("Hack,11,-1,5,400,0,0,0,0,0,0,0,0,0,0,1,,2,kern=1,liga=0,0"),
            fallback());
        QCOMPARE(font.family(), QStringLiteral("Hack"));
        QCOMPARE(font.pointSize(), 11);
        if (runtimeHasFeatureAxisTail()) {
            QVERIFY(font.isFeatureSet(QFont::Tag("liga")));
            QCOMPARE(font.featureValue(QFont::Tag("liga")), quint32(0));
        }
    }

    void familyOnlyString() {
        const auto font = fontFromString(QStringLiteral("Hack,11"), fallback());
        QCOMPARE(font.family(), QStringLiteral("Hack"));
        QCOMPARE(font.pointSize(), 11);
    }

    void proportionalFontStaysProportional() {
        const auto font = fontFromString(
            QStringLiteral("DejaVu Sans,10,-1,5,400,0,0,0,0,0,0,0,0,0,0,1"), fallback());
        QCOMPARE(font.family(), QStringLiteral("DejaVu Sans"));
        QVERIFY(!QFontInfo(font).fixedPitch());
    }

    void emptyStringUsesFallback() {
        const auto font = fontFromString(QString(), fallback());
        QCOMPARE(font.family(), QStringLiteral("FallbackFamily"));
        QCOMPARE(font.pointSize(), 13);
    }

    void junkStringUsesFallback() {
        const auto font = fontFromString(QStringLiteral(",,,"), fallback());
        QCOMPARE(font.family(), QStringLiteral("FallbackFamily"));
        QCOMPARE(font.pointSize(), 13);
    }

    void systemMonospacedFontIsFixedPitch() {
        const auto font = systemMonospacedFont();
        QVERIFY(QFontInfo(font).fixedPitch());
    }
};

int main(int argc, char *argv[]) {
    // Font database access needs a GUI application; offscreen keeps
    // this runnable without a display.
    if (qgetenv("QT_QPA_PLATFORM").isEmpty()) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    TestFontUtils test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_fontutils.moc"
