/**
 * \file DebugAdapters.hpp
 * \brief The debuggers which can be used, from debug-adapters.json
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <dap/types.h>

struct DebugTarget {
    QString program;
    QString runDirectory;
    QString buildDirectory;
    QString sourceDirectory;
    /// Script which runs the debugger. Empty when no kit is used.
    QString kit;
};

struct DebugAdapter {
    QString name;
    QString homepage;
    QString binary;
    QStringList arguments;
    /// Formats which it can read: "pdb" or "dwarf"
    QStringList debugInfo;
    /// Sent to the adapter as is, after replacing the variables
    dap::json launch;

    dap::json launchArguments(const DebugTarget &target) const;
};

struct DebugAdapters {
    QList<DebugAdapter> adapters;
    QString error;

    static DebugAdapters fromJson(const QByteArray &text);
    /// Uses the first file which exists.
    static DebugAdapters fromFiles(const QStringList &fileNames);

    /// Adapters which can debug this program, best one first.
    QList<DebugAdapter> forProgram(const QString &program) const;
};
