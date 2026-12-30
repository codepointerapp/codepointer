// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 Diego Iastrubni <diegoiast@gmail.com>

// The colours and the folding of Blood, which Lexilla does not know.

#include <cassert>
#include <cstddef>

#include <algorithm>
#include <string>
#include <vector>

#include "ILexer.h"
#include "Scintilla.h"

#include "WordList.h"
#include "LexAccessor.h"
#include "Accessor.h"
#include "LexerModule.h"

using namespace Lexilla;

namespace {

// The letters for these are in `languages` in port.cxx, in this order.
enum Style { Default, Comment, DocComment, Number, String, Inserted, Character, Keyword, Type, Attribute, Operator, Name };

// What is open at a place. A string can hold code in "${}", and that code can hold strings again.
struct Open {
    enum Kind { Plain, Block, Raw, Code } kind;
    // The "#" of a raw string, or the braces that are open in the code.
    int count = 0;
};

bool digit(int c) { return c >= '0' && c <= '9'; }
bool letter(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80; }

class Lexer {
    Accessor &text;
    const WordList &keywords;
    const WordList &types;
    const Sci_Position end;
    Sci_Position at;
    std::vector<Open> open;

    int peek(Sci_Position n = 0) { return static_cast<unsigned char>(text.SafeGetCharAt(at + n, '\0')); }

    // Goes on by `n` letters. A line that ends inside of a string or its code is marked, so that
    // colouring never starts behind it without knowing what is open.
    void skip(Sci_Position n = 1) {
        for (; n > 0 && at < end; n--, at++) {
            if (text[at] == '\n') {
                text.SetLineState(text.GetLine(at), open.empty() ? 0 : 1);
            }
        }
    }

    void paint(Style s) {
        if (at > 0) {
            text.ColourTo(at - 1, s);
        }
    }

    void in_string() {
        const Open now = open.back();
        const int c = peek();
        if (now.kind == Open::Raw) {
            bool closes = c == '"';
            for (int i = 1; closes && i <= now.count; i++) {
                closes = peek(i) == '#';
            }
            skip(closes ? 1 + now.count : 1);
            if (closes) {
                open.pop_back();
                paint(String);
            }
        } else if (c == '\\') {
            paint(String);
            skip(2);
            paint(Inserted);
        } else if (c == '$' && peek(1) == '$') {
            skip(2);
        } else if (c == '$' && peek(1) == '{') {
            paint(String);
            open.push_back({Open::Code});
            skip(2);
            paint(Inserted);
        } else if (c == '$' && letter(peek(1))) {
            paint(String);
            skip();
            while (at < end && (letter(peek()) || digit(peek()))) {
                skip();
            }
            paint(Inserted);
        } else if (c == '"' && (now.kind == Open::Plain || (peek(1) == '"' && peek(2) == '"'))) {
            open.pop_back();
            skip(now.kind == Open::Plain ? 1 : 3);
            paint(String);
        } else {
            skip();
        }
    }

    // Whether a string starts here, after an "r" and "#" or without them.
    bool string() {
        int n = 0;
        int hashes = 0;
        const bool raw = peek() == 'r';
        if (raw) {
            n = 1;
            while (peek(n) == '#') {
                n++;
                hashes++;
            }
        }
        if (peek(n) != '"') {
            return false;
        }
        const bool block = !raw && peek(1) == '"' && peek(2) == '"';
        open.push_back({raw ? Open::Raw : block ? Open::Block : Open::Plain, hashes});
        skip(block ? 3 : n + 1);
        return true;
    }

    void number() {
        const bool plain = !(peek() == '0' && (peek(1) == 'x' || peek(1) == 'b' || peek(1) == 'o'));
        bool dot = false;
        while (at < end) {
            const int c = peek();
            if (plain && (c == 'e' || c == 'E') && (peek(1) == '-' || peek(1) == '+') && digit(peek(2))) {
                skip(2);
            } else if (plain && c == '.' && !dot && digit(peek(1))) {
                // Not the two dots of a range.
                dot = true;
                skip();
            } else if (letter(c) || digit(c)) {
                skip();
            } else {
                break;
            }
        }
        paint(Number);
    }

    void word() {
        // What follows a dot is a member, whatever its name.
        const bool member = at > 0 && text.SafeGetCharAt(at - 1) == '.' && !(at > 1 && text.SafeGetCharAt(at - 2) == '.');
        std::string name;
        while (at < end && (letter(peek()) || digit(peek()))) {
            name += static_cast<char>(peek());
            skip();
        }
        if (!member && keywords.InList(name.c_str())) {
            paint(Keyword);
        } else if ((!member && types.InList(name.c_str())) || (name[0] >= 'A' && name[0] <= 'Z')) {
            paint(Type);
        } else {
            paint(Name);
        }
    }

    void in_code() {
        const int c = peek();
        if (c == '/' && peek(1) == '/') {
            const bool doc = peek(2) == '/';
            while (at < end && peek() != '\n') {
                skip();
            }
            paint(doc ? DocComment : Comment);
        } else if ((c == '"' || c == 'r') && string()) {
        } else if (c == '\'') {
            skip();
            while (at < end && peek() != '\'' && peek() != '\n') {
                skip(peek() == '\\' ? 2 : 1);
            }
            if (peek() == '\'') {
                skip();
            }
            paint(Character);
        } else if (c == '@' && letter(peek(1))) {
            skip();
            while (at < end && (letter(peek()) || digit(peek()))) {
                skip();
            }
            paint(Attribute);
        } else if (digit(c)) {
            number();
        } else if (letter(c)) {
            word();
        } else if (c == '}' && !open.empty() && open.back().count == 0) {
            open.pop_back();
            skip();
            paint(Inserted);
        } else {
            if (!open.empty() && (c == '{' || c == '}')) {
                open.back().count += c == '{' ? 1 : -1;
            }
            skip();
            paint(c <= ' ' ? Default : Operator);
        }
    }

public:
    Lexer(Accessor &text_, WordList *words[], Sci_Position from, Sci_Position end_)
        : text(text_), keywords(*words[0]), types(*words[1]), end(end_), at(from) {}

    void run() {
        while (at < end) {
            if (!open.empty() && open.back().kind != Open::Code) {
                in_string();
            } else {
                in_code();
            }
        }
        paint(!open.empty() && open.back().kind != Open::Code ? String : Default);
        text.SetLineState(text.GetLine(end), open.empty() ? 0 : 1);
    }
};

void colour(Sci_PositionU start, Sci_Position length, int, WordList *words[], Accessor &styler) {
    const Sci_Position end = static_cast<Sci_Position>(start) + length;
    // Back to a line where nothing is open.
    Sci_Position line = styler.GetLine(start);
    while (line > 0 && styler.GetLineState(line - 1) != 0) {
        line--;
    }
    const Sci_Position from = styler.LineStart(line);
    styler.StartAt(from);
    styler.StartSegment(from);
    Lexer(styler, words, from, end).run();
    styler.Flush();
}

void fold(Sci_PositionU start, Sci_Position length, int, WordList *[], Accessor &styler) {
    const Sci_Position end = static_cast<Sci_Position>(start) + length;
    Sci_Position line = styler.GetLine(start);
    int level = std::max(line > 0 ? styler.LevelAt(line - 1) >> 16 : 0, static_cast<int>(SC_FOLDLEVELBASE));
    int next = level;
    for (Sci_Position i = styler.LineStart(line); i < end; i++) {
        const char c = styler[i];
        if (styler.StyleIndexAt(i) == Operator) {
            if (c == '{' || c == '[' || c == '(') {
                next++;
            } else if (c == '}' || c == ']' || c == ')') {
                next = std::max(next - 1, static_cast<int>(SC_FOLDLEVELBASE));
            }
        }
        if (c == '\n' || i + 1 == end) {
            // The level behind the line is kept too, for a start in the middle.
            styler.SetLevel(line, level | next << 16 | (next > level ? SC_FOLDLEVELHEADERFLAG : 0));
            line++;
            level = next;
        }
    }
}

}

extern const LexerModule lmBlood(2000, colour, "blood", fold);
