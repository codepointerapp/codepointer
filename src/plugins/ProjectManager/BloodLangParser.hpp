/**
 * \file BloodLangParser.hpp
 * \brief Definition of class to load Blood language projects
 * \author Diego Iastrubni (diegoiast@gmail.com)
 *  License MIT
 */

#pragma once

#include <QString>
#include <QStringList>

#include <optional>

class QIODevice;
class QTextStream;

struct BloodWorkspace {
    QString name;
    QString entry;
    QStringList caps;
    QStringList testCaps;
};

/// Parses a Blood `Package { ... }` text, e.g.:
///
/// \code
/// /// The workspace's own program: the `blood` binary, built from its members.
/// Package {
///     name: "blood"
///     entry: "blood.drive.main"
///     caps: [.Fs, .Net, .Process, .Env, .Stdio, .Tty, .Clock, .Random, .Db, .Scheduler]
///     test_caps: [.Fs, .Net, .Process, .Env, .Stdio, .Tty, .Clock, .Random, .Db, .Scheduler]
/// }
/// \endcode
///
/// Comments are full-line `//` (a trailing `//` comment is also skipped, as long as it
/// is outside a string). Items may appear in any order and unknown items are skipped.
///
/// All of these return `std::nullopt` when the source could not be read (the file
/// cannot be opened, the device is null/unreadable); an engaged optional means the
/// source was read and parsed, though a readable but empty/partial package still
/// yields an empty/partial workspace - check the fields for that. Failures also
/// emit a `qWarning()`.
std::optional<BloodWorkspace> loadFromStr(const QString &content);

/// Loads a Blood `Package { ... }` file (see loadFromStr()).
std::optional<BloodWorkspace> loadFromFile(const QString &filename);

/// Reads a Blood `Package { ... }` from a stream (see loadFromStr()), from the
/// device's current position to the end. A device that is not open yet is opened
/// read-only. Bytes are decoded as UTF-8.
std::optional<BloodWorkspace> loadFromStream(QIODevice *device);

/// Reads a Blood `Package { ... }` from a text stream (see loadFromStr()), from the
/// stream's current position to the end. Unlike the QIODevice overload, the
/// stream's encoding is honoured.
std::optional<BloodWorkspace> loadFromStream(QTextStream &stream);
