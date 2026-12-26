/*
 * Copyright (C) 2026-... Diego Iastrubni <diegoiast@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include <QObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#include "plugins/Debugger/BreakpointStore.hpp"

class TestBreakpointStore : public QObject {
    Q_OBJECT

  private slots:
    void survivesARestart() {
        QTemporaryDir dir;
        auto const iniFile = dir.filePath("test.ini");
        {
            BreakpointStore store;
            store.setLines("/src/one.cpp", {3});
            store.setLines("/src/with space, and comma.cpp", {0, 7, 120});
            QSettings settings(iniFile, QSettings::IniFormat);
            store.save(settings);
        }
        BreakpointStore store;
        QSettings settings(iniFile, QSettings::IniFormat);
        store.load(settings);
        QCOMPARE(store.files().size(), 2);
        QCOMPARE(store.lines("/src/one.cpp"), QList<int>({3}));
        QCOMPARE(store.lines("/src/with space, and comma.cpp"), QList<int>({0, 7, 120}));
    }

    void removedBreakpointsAreNotSavedAgain() {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("test.ini"), QSettings::IniFormat);
        BreakpointStore store;
        store.setLines("/a.cpp", {1});
        store.setLines("/b.cpp", {2});
        store.save(settings);
        store.setLines("/a.cpp", {});
        store.save(settings);
        store.load(settings);
        QCOMPARE(store.files(), QStringList({"/b.cpp"}));
    }

    void aFileWithoutNameIsIgnored() {
        BreakpointStore store;
        store.setLines("", {1});
        QVERIFY(store.files().isEmpty());
    }

#if defined(Q_OS_WINDOWS)
    void windowsPathsAreTheSameFile() {
        BreakpointStore store;
        store.setLines("C:\\src\\Main.cpp", {1});
        QCOMPARE(store.lines("c:/src/main.cpp"), QList<int>({1}));
        store.setLines("c:/src/main.cpp", {2});
        QCOMPARE(store.files().size(), 1);
    }
#endif
};

QTEST_MAIN(TestBreakpointStore)
#include "test_breakpoint_store.moc"
