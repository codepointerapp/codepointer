/**
 * \file BreakpointStore.hpp
 * \brief The breakpoints of all the files, open or not
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

class QSettings;

/// Lines are 0-based, as in the editor.
class BreakpointStore {
  public:
    QStringList files() const { return breakpoints.keys(); }
    QList<int> lines(const QString &fileName) const;
    void setLines(const QString &fileName, const QList<int> &lines);

    void load(QSettings &settings);
    void save(QSettings &settings) const;

  private:
    /// The same file can be spelled in several ways, mostly on Windows.
    QString keyOf(const QString &fileName) const;

    QMap<QString, QList<int>> breakpoints;
};
