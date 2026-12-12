#pragma once

#include <QDebug>
#include <QFont>
#include <QFontDatabase>
#include <QLibraryInfo>
#include <QString>
#include <QStringList>
#include <QVersionNumber>

// The system monospace font, resolved through fontconfig/Qt's font
// database (e.g. family "monospace" -> DejaVu Sans Mono on Linux).
inline QFont systemMonospacedFont() {
    auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setFixedPitch(true);
    return font;
}

// Parses a QFont::toString() description, returning `fallback` when it
// cannot be understood.
//
// QFont::fromString() is all-or-nothing, and the toString() format
// changed in Qt 6.11 (verified against Qt 6.9, 6.10, 6.11 and 6.12):
//
//   * Qt <= 6.10: 16 comma-separated fields, plus the style name as a
//     17th when non-empty. fromString() rejects 18 or more fields.
//   * Qt >= 6.11: 19 fields for a plain font - the same 16, then the
//     style name (possibly empty), the OpenType feature count and
//     features, and the variable-axis count and axes, e.g.
//     "monospace,9,-1,2,400,0,0,0,1,0,0,0,0,0,0,1,,0,0". Its parser
//     tolerates any prefix length, so it reads pre-6.11 strings too.
//
// A config file written by one side therefore fails to parse under
// the other (the failing direction is a 6.11+ string read by <=6.10),
// and a failed parse leaves a default-constructed QFont -
// proportional "Sans Serif" - silently replacing the intended font.
//
// Which salvage is attempted depends on the Qt version loaded at
// runtime, checked with QLibraryInfo::version() rather than the
// compile-time QT_VERSION: the libraries can be swapped under the
// binary (a tarball's LD_LIBRARY_PATH, a distro Qt upgrade, a
// Flatpak runtime). The runtime's own format is always tried first
// and unmodified - except on Qt <= 6.10 with 18+ fields, where the
// 6.11+ tail is dropped before parsing instead of feeding Qt a
// string it is guaranteed to reject. Family/size salvage remains
// as the last resort in every case:
//
//   * Qt <= 6.10: truncate to 17 fields - drop the 6.11+
//     feature/axis tail, keep the style name.
//   * Qt >= 6.11: if the native parse fails, truncate to the plain
//     19-field form, then to 17 to drop a malformed feature/axis
//     tail entirely.
inline QFont fontFromString(const QString &description, const QFont &fallback) {
    if (description.isEmpty()) {
        return fallback;
    }

    const QStringList parts = description.split(',');
    const QVersionNumber runtimeVersion = QLibraryInfo::version();
    const bool hasFeatureAxisTail =
        runtimeVersion >= QVersionNumber::fromString(QStringLiteral("6.11.0"));

    if (hasFeatureAxisTail || parts.size() <= 17) {
        QFont font;
        if (font.fromString(description)) {
            return font;
        }
    }

    const QList<int> fieldCounts = hasFeatureAxisTail ? QList<int>{19, 17} : QList<int>{17};

    for (const int count : fieldCounts) {
        if (parts.size() <= count) {
            continue;
        }
        QFont candidate;
        if (candidate.fromString(parts.mid(0, count).join(','))) {
            qWarning() << "fontFromString: salvaged font description" << description << "for Qt"
                       << runtimeVersion.toString() << "as" << candidate.toString();
            return candidate;
        }
    }

    // Fields 0 (family) and 1 (point size) are in the same place in
    // every format version.
    if (!parts.isEmpty() && !parts.constFirst().isEmpty()) {
        bool ok = false;
        const int pointSize = parts.size() > 1 ? parts.at(1).toInt(&ok) : 0;
        QFont salvaged(parts.constFirst(),
                       (ok && pointSize > 0) ? pointSize : fallback.pointSize());
        // Field 8 is fixedPitch in both the old and current formats.
        if (parts.size() > 8 && parts.at(8) == QStringLiteral("1")) {
            salvaged.setFixedPitch(true);
        }
        qWarning() << "fontFromString: salvaged font description" << description << "as"
                   << salvaged.toString();
        return salvaged;
    }

    qWarning() << "fontFromString: invalid font description" << description << "for Qt"
               << runtimeVersion.toString() << "- using fallback" << fallback.toString();
    return fallback;
}
