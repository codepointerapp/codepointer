/**
 * \file HoverExpression.cpp
 * \brief Finds which expression is under the mouse
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include "HoverExpression.hpp"

static bool isWordChar(QChar c) { return c.isLetterOrNumber() || c == '_'; }

QString hoverExpression(const QString &line, int column) {
    if (column < 0 || column >= line.size() || !isWordChar(line[column])) {
        return {};
    }

    auto wordStart = [&line](qsizetype position) {
        while (position > 0 && isWordChar(line[position - 1])) {
            --position;
        }
        return position;
    };
    auto skipSpaces = [&line](qsizetype position) {
        while (position > 0 && line[position - 1].isSpace()) {
            --position;
        }
        return position;
    };

    auto end = qsizetype(column);
    while (end < line.size() && isWordChar(line[end])) {
        ++end;
    }
    if (QStringView(line).sliced(end).trimmed().startsWith('(')) {
        return {};
    }

    auto start = wordStart(column);
    while (true) {
        if (line[start].isDigit()) {
            return {};
        }
        auto before = QStringView(line).first(skipSpaces(start));
        auto isScope = before.endsWith(QStringLiteral("::"));
        if (isScope || before.endsWith(QStringLiteral("->"))) {
            before.chop(2);
        } else if (before.endsWith('.')) {
            before.chop(1);
        } else {
            break;
        }

        auto ownerEnd = skipSpaces(before.size());
        auto ownerStart = wordStart(ownerEnd);
        if (ownerStart == ownerEnd) {
            // A global, like `::errno`. Anything else is a call, an index or a template.
            if (isScope && (ownerEnd == 0 || !QStringLiteral(")]>").contains(line[ownerEnd - 1]))) {
                start = before.size();
                break;
            }
            return {};
        }
        start = ownerStart;
    }
    return line.sliced(start, end - start);
}
