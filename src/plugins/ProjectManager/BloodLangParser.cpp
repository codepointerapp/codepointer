/**
 * \file BloodLangParser.cpp
 * \brief Implementation of the Blood language project loader
 * \author Diego Iastrubni (diegoiast@gmail.com)
 *  License MIT
 */

#include "BloodLangParser.hpp"

#include <QDebug>
#include <QFile>
#include <QIODevice>
#include <QTextStream>

namespace {

/// Minimal scanner for the `Package { ... }` format (see BloodLangParser.hpp).
struct BloodPackageParser {
    QString text;
    qsizetype pos = 0;

    [[nodiscard]] auto atEnd() const -> bool { return pos >= text.size(); }

    [[nodiscard]] auto peek() const -> QChar { return pos < text.size() ? text[pos] : QChar(); }

    [[nodiscard]] auto startsWith(const QString &prefix) const -> bool {
        return pos + prefix.size() <= text.size() && text.mid(pos, prefix.size()) == prefix;
    }

    auto skipWhitespaceAndComments() -> void {
        while (pos < text.size()) {
            if (text[pos].isSpace()) {
                pos++;
            } else if (startsWith(QStringLiteral("//"))) {
                while (pos < text.size() && text[pos] != QLatin1Char('\n')) {
                    pos++;
                }
            } else {
                break;
            }
        }
    }

    auto consume(QChar c) -> bool {
        if (peek() == c) {
            pos++;
            return true;
        }
        return false;
    }

    // Parses a quoted string at the current position ('' or "..\"). Backslash
    // escapes are resolved; an unterminated string yields what was read so far.
    auto parseString() -> QString {
        auto result = QString();
        auto quote = text[pos];
        pos++; // opening quote
        while (pos < text.size()) {
            auto c = text[pos++];
            if (c == quote) {
                break;
            }
            if (c != QLatin1Char('\\') || pos >= text.size()) {
                result.append(c);
                continue;
            }
            auto esc = text[pos++];
            switch (esc.unicode()) {
            case 'n':
                result.append(QLatin1Char('\n'));
                break;
            case 't':
                result.append(QLatin1Char('\t'));
                break;
            case 'r':
                result.append(QLatin1Char('\r'));
                break;
            case '0':
                result.append(QChar('\0'));
                break;
            case 'u': {
                bool ok = false;
                auto hex = text.mid(pos, 4);
                auto code = hex.toUInt(&ok, 16);
                if (ok && hex.size() == 4) {
                    result.append(QChar(static_cast<char16_t>(code)));
                    pos += 4;
                } else {
                    result.append(esc);
                }
                break;
            }
            default:
                result.append(esc);
                break;
            }
        }
        return result;
    }

    [[nodiscard]] static auto isIdentifierStart(QChar c) -> bool {
        return c.isLetter() || c == QLatin1Char('_');
    }

    [[nodiscard]] static auto isIdentifierChar(QChar c) -> bool {
        return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-');
    }

    auto parseIdentifier() -> QString {
        auto start = pos;
        while (pos < text.size() && isIdentifierChar(text[pos])) {
            pos++;
        }
        return text.mid(start, pos - start);
    }

    // A bare token such as `.Fs` or `blood.drive.main` (quotes are not expected here).
    auto parseBareToken() -> QString {
        auto start = pos;
        if (peek() == QLatin1Char('.')) {
            pos++;
        }
        while (pos < text.size()) {
            auto c = text[pos];
            if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-') &&
                c != QLatin1Char('.')) {
                break;
            }
            pos++;
        }
        auto token = text.mid(start, pos - start);
        while (token.endsWith(QLatin1Char('.'))) {
            token.chop(1);
        }
        return token;
    }

    auto parseList() -> QStringList {
        auto result = QStringList();
        consume(QLatin1Char('['));
        while (true) {
            skipWhitespaceAndComments();
            if (atEnd()) {
                break;
            }
            if (consume(QLatin1Char(']'))) {
                break;
            }
            if (consume(QLatin1Char(','))) {
                continue;
            }
            if (peek() == QLatin1Char('"') || peek() == QLatin1Char('\'')) {
                result.append(parseString());
                continue;
            }
            auto token = parseBareToken();
            if (token.isEmpty()) {
                pos++; // stray character: guarantee progress
                continue;
            }
            result.append(token);
        }
        return result;
    }

    // Skips a `{ ... }` block (strings and comments do not count towards nesting).
    auto skipBlock() -> void {
        auto depth = 0;
        while (pos < text.size()) {
            if (startsWith(QStringLiteral("//"))) {
                skipWhitespaceAndComments();
                continue;
            }
            auto c = text[pos];
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                parseString();
                continue;
            }
            pos++;
            if (c == QLatin1Char('{')) {
                depth++;
            } else if (c == QLatin1Char('}') && --depth <= 0) {
                break;
            }
        }
    }

    struct Value {
        bool isList = false;
        QString str;
        QStringList list;
    };

    auto parseValue() -> Value {
        skipWhitespaceAndComments();
        if (peek() == QLatin1Char('[')) {
            return {true, {}, parseList()};
        }
        if (peek() == QLatin1Char('{')) {
            skipBlock();
            return {};
        }
        if (peek() == QLatin1Char('"') || peek() == QLatin1Char('\'')) {
            return {false, parseString(), {}};
        }
        return {false, parseBareToken(), {}};
    }

    auto tryConsumePackageKeyword() -> bool {
        skipWhitespaceAndComments();
        auto saved = pos;
        if (pos < text.size() && isIdentifierStart(peek()) &&
            parseIdentifier() == QStringLiteral("Package")) {
            return true;
        }
        pos = saved;
        return false;
    }

    auto parseItems(BloodWorkspace &workspace) -> void {
        while (true) {
            skipWhitespaceAndComments();
            if (atEnd()) {
                break;
            }
            if (consume(QLatin1Char('}'))) {
                break;
            }
            if (!isIdentifierStart(peek())) {
                pos++; // stray character (e.g. a separator comma): guarantee progress
                continue;
            }

            auto key = parseIdentifier();
            skipWhitespaceAndComments();
            if (!consume(QLatin1Char(':')) && !consume(QLatin1Char('='))) {
                continue; // a lone word with no value: ignore it
            }

            auto value = parseValue();
            auto normalizedKey = key.toLower();
            if (normalizedKey == QStringLiteral("name")) {
                if (!value.isList) {
                    workspace.name = value.str;
                }
            } else if (normalizedKey == QStringLiteral("entry")) {
                if (!value.isList) {
                    workspace.entry = value.str;
                }
            } else if (normalizedKey == QStringLiteral("caps")) {
                workspace.caps = value.isList ? value.list : QStringList{value.str};
            } else if (normalizedKey == QStringLiteral("test_caps") ||
                       normalizedKey == QStringLiteral("testcaps") ||
                       normalizedKey == QStringLiteral("test-caps")) {
                workspace.testCaps = value.isList ? value.list : QStringList{value.str};
            }
            // Unknown items are parsed (to stay in sync) and then ignored. Items may
            // appear in any order, so dispatch is purely by key.
        }
    }
};

} // namespace

std::optional<BloodWorkspace> loadFromStr(const QString &content) {
    auto parser = BloodPackageParser{content, 0};
    if (parser.peek() == QChar(0xFEFF)) {
        parser.pos++; // UTF-8 BOM
    }

    auto workspace = BloodWorkspace();
    // Prefer the items inside `Package { ... }`; if there is no such block, parse
    // the whole file as a bare list of items.
    if (parser.tryConsumePackageKeyword()) {
        parser.skipWhitespaceAndComments();
        parser.consume(QLatin1Char('{'));
    }
    parser.parseItems(workspace);
    return workspace;
}

std::optional<BloodWorkspace> loadFromFile(const QString &filename) {
    auto file = QFile(filename);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qWarning() << "BloodLangParser: could not open" << filename << ":" << file.errorString();
        return std::nullopt;
    }
    return loadFromStream(&file);
}

std::optional<BloodWorkspace> loadFromStream(QIODevice *device) {
    if (!device) {
        qWarning() << "BloodLangParser: loadFromStream called with a null device";
        return std::nullopt;
    }
    if (!device->isOpen() && !device->open(QIODevice::ReadOnly)) {
        qWarning() << "BloodLangParser: could not open device:" << device->errorString();
        return std::nullopt;
    }
    if (!(device->openMode() & QIODevice::ReadOnly)) {
        qWarning() << "BloodLangParser: device is not readable:" << device->errorString();
        return std::nullopt;
    }
    return loadFromStr(QString::fromUtf8(device->readAll()));
}

std::optional<BloodWorkspace> loadFromStream(QTextStream &stream) {
    return loadFromStr(stream.readAll());
}
