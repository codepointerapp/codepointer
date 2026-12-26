/**
 * \file BreakpointStore.cpp
 * \brief The breakpoints of all the files, open or not
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QDir>
#include <QSettings>

#include "BreakpointStore.hpp"

static constexpr auto BreakpointsKey = "breakpoints";
static constexpr auto FileKey = "file";
static constexpr auto LinesKey = "lines";

QString BreakpointStore::keyOf(const QString &fileName) const {
    auto clean = QDir::cleanPath(QDir::fromNativeSeparators(fileName));
#if defined(Q_OS_WINDOWS)
    for (auto it = breakpoints.keyBegin(); it != breakpoints.keyEnd(); ++it) {
        if (it->compare(clean, Qt::CaseInsensitive) == 0) {
            return *it;
        }
    }
#endif
    return clean;
}

QList<int> BreakpointStore::lines(const QString &fileName) const {
    return breakpoints.value(keyOf(fileName));
}

void BreakpointStore::setLines(const QString &fileName, const QList<int> &lines) {
    if (fileName.isEmpty()) {
        return;
    }
    if (lines.isEmpty()) {
        breakpoints.remove(keyOf(fileName));
    } else {
        breakpoints[keyOf(fileName)] = lines;
    }
}

void BreakpointStore::load(QSettings &settings) {
    breakpoints.clear();
    auto count = settings.beginReadArray(BreakpointsKey);
    for (auto i = 0; i < count; ++i) {
        settings.setArrayIndex(i);
        auto lines = QList<int>();
        for (auto const &text : settings.value(LinesKey).toStringList()) {
            auto ok = false;
            auto line = text.toInt(&ok);
            if (ok && line >= 0) {
                lines.append(line);
            }
        }
        setLines(settings.value(FileKey).toString(), lines);
    }
    settings.endArray();
}

void BreakpointStore::save(QSettings &settings) const {
    settings.remove(BreakpointsKey);
    settings.beginWriteArray(BreakpointsKey, breakpoints.size());
    auto i = 0;
    for (auto it = breakpoints.begin(); it != breakpoints.end(); ++it) {
        auto lines = QStringList();
        for (auto line : it.value()) {
            lines.append(QString::number(line));
        }
        settings.setArrayIndex(i++);
        settings.setValue(FileKey, it.key());
        settings.setValue(LinesKey, lines);
    }
    settings.endArray();
}
