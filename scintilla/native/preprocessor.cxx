// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 Diego Iastrubni <diegoiast@gmail.com>

// Finds what "#if 0" turns off, for the lexer "cpp" of Lexilla.
//
// That lexer can do it by itself, with "lexer.cpp.track.preprocessor", but it takes every macro it does not know as not
// defined. Nobody tells it any here, so all below "#ifdef _WIN32" would be off. This takes only what is off for
// everyone: what is below "#if 0", and the "#else" of an "#if 1".

#include <cstddef>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include "ILexer.h"
#include "SciLexer.h"

#include "preprocessor.h"

using namespace Scintilla;

namespace {

// Each open "#if" is a letter.
enum : char {
    Unknown = '?', // it depends on something
    Off = '0',     // off, but a later part can be on
    On = '1',      // on, so all later parts are off
    Done = 'x',    // off, as an earlier part was on
    Inside = 'n',  // opened in a part that is off
};

bool off(const std::string &open) { return !open.empty() && (open.back() == Off || open.back() == Done || open.back() == Inside); }

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view word(std::string_view &s) {
    while (!s.empty() && space(s.front())) {
        s.remove_prefix(1);
    }
    size_t n = 0;
    while (n < s.size() && ((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9') || s[n] == '_')) {
        n++;
    }
    const std::string_view w = s.substr(0, n);
    s.remove_prefix(n);
    return w;
}

// What a condition says when it is a number or a truth value and nothing else. A comment may follow.
char condition(std::string_view s) {
    const std::string_view w = word(s);
    while (!s.empty() && space(s.front())) {
        s.remove_prefix(1);
    }
    if (!s.empty() && s.substr(0, 2) != "//" && s.substr(0, 2) != "/*") {
        return Unknown;
    }
    return w == "0" || w == "false" ? Off : w == "1" || w == "true" ? On : Unknown;
}

class OffLexer final : public ILexer5 {
    ILexer5 *lexer;
    // What is open at the start of each line, as far as it has been read.
    std::vector<std::string> lines{""};

    // Reads a line that starts with "#", and tells whether the line itself is off.
    static bool Directive(std::string_view s, std::string &open) {
        const bool was = off(open);
        s.remove_prefix(1);
        const std::string_view name = word(s);
        if (name == "if" || name == "ifdef" || name == "ifndef") {
            open.push_back(was ? Inside : name == "if" ? condition(s) : Unknown);
            return was;
        }
        if (open.empty()) {
            return false;
        }
        char &top = open.back();
        if (name == "endif") {
            const bool inside = top == Inside;
            open.pop_back();
            return inside;
        }
        if (name == "else" || name == "elif" || name == "elifdef" || name == "elifndef") {
            if (top == Inside) {
                return true;
            }
            if (top == On || top == Done) {
                top = Done;
            } else {
                top = name == "elif" ? condition(s) : Unknown;
            }
            return false;
        }
        return was;
    }

public:
    explicit OffLexer(ILexer5 *of) : lexer(of) {}

    void SCI_METHOD Lex(Sci_PositionU start, Sci_Position length, int style, IDocument *doc) override {
        lexer->Lex(start, length, style & ~OFF_STYLE, doc);
        const Sci_Position end = static_cast<Sci_Position>(start) + length;
        // Back to a line that is known.
        const size_t first = std::min<size_t>(doc->LineFromPosition(static_cast<Sci_Position>(start)), lines.size() - 1);
        lines.resize(first + 1);
        std::string open = lines[first];
        const Sci_Position from = doc->LineStart(static_cast<Sci_Position>(first));
        if (from >= end) {
            return;
        }
        std::string text(static_cast<size_t>(end - from), '\0');
        doc->GetCharRange(text.data(), from, end - from);
        std::string styles(text.size(), '\0');
        bool changed = false;
        bool goes_on = from > 1 && GoesOn(doc, from);
        for (Sci_Position line = static_cast<Sci_Position>(first), at = from; at < end; line++) {
            const Sci_Position next = std::max(at + 1, std::min(end, doc->LineStart(line + 1)));
            const std::string_view whole(text.data() + (at - from), static_cast<size_t>(next - at));
            const size_t mark = whole.find_first_not_of(" \t");
            bool dead = off(open);
            // Not in a comment, and not in the macro of the line above.
            if (!goes_on && mark != std::string_view::npos && whole[mark] == '#' &&
                (doc->StyleAt(at + static_cast<Sci_Position>(mark)) & ~OFF_STYLE) == SCE_C_PREPROCESSOR) {
                dead = Directive(whole.substr(mark), open);
            }
            for (Sci_Position p = at; p < next; p++) {
                const char old = doc->StyleAt(p);
                const char now = static_cast<char>(dead ? old | OFF_STYLE : old & ~OFF_STYLE);
                styles[static_cast<size_t>(p - from)] = now;
                changed = changed || now != old;
            }
            const size_t last = whole.find_last_not_of("\r\n");
            goes_on = last != std::string_view::npos && whole[last] == '\\';
            at = next;
            // The last line may not be whole yet.
            if (at == doc->LineStart(line + 1) && at > doc->LineStart(line)) {
                lines.push_back(open);
            }
        }
        if (changed) {
            doc->StartStyling(from);
            doc->SetStyles(end - from, styles.data());
        }
    }

    static bool GoesOn(IDocument *doc, Sci_Position start) {
        const Sci_Position end = doc->LineEnd(doc->LineFromPosition(start) - 1);
        char c = 0;
        if (end > 0) {
            doc->GetCharRange(&c, end - 1, 1);
        }
        return c == '\\';
    }

    int SCI_METHOD Version() const override { return lexer->Version(); }
    void SCI_METHOD Release() override {
        lexer->Release();
        delete this;
    }
    const char *SCI_METHOD PropertyNames() override { return lexer->PropertyNames(); }
    int SCI_METHOD PropertyType(const char *name) override { return lexer->PropertyType(name); }
    const char *SCI_METHOD DescribeProperty(const char *name) override { return lexer->DescribeProperty(name); }
    Sci_Position SCI_METHOD PropertySet(const char *key, const char *value) override { return lexer->PropertySet(key, value); }
    const char *SCI_METHOD DescribeWordListSets() override { return lexer->DescribeWordListSets(); }
    Sci_Position SCI_METHOD WordListSet(int n, const char *words) override { return lexer->WordListSet(n, words); }
    void SCI_METHOD Fold(Sci_PositionU start, Sci_Position length, int style, IDocument *doc) override { lexer->Fold(start, length, style, doc); }
    void *SCI_METHOD PrivateCall(int operation, void *pointer) override { return lexer->PrivateCall(operation, pointer); }
    int SCI_METHOD LineEndTypesSupported() override { return lexer->LineEndTypesSupported(); }
    int SCI_METHOD AllocateSubStyles(int base, int count) override { return lexer->AllocateSubStyles(base, count); }
    int SCI_METHOD SubStylesStart(int base) override { return lexer->SubStylesStart(base); }
    int SCI_METHOD SubStylesLength(int base) override { return lexer->SubStylesLength(base); }
    int SCI_METHOD StyleFromSubStyle(int style) override { return lexer->StyleFromSubStyle(style); }
    int SCI_METHOD PrimaryStyleFromStyle(int style) override { return lexer->PrimaryStyleFromStyle(style); }
    void SCI_METHOD FreeSubStyles() override { lexer->FreeSubStyles(); }
    void SCI_METHOD SetIdentifiers(int style, const char *names) override { lexer->SetIdentifiers(style, names); }
    int SCI_METHOD DistanceToSecondaryStyles() override { return lexer->DistanceToSecondaryStyles(); }
    const char *SCI_METHOD GetSubStyleBases() override { return lexer->GetSubStyleBases(); }
    int SCI_METHOD NamedStyles() override { return lexer->NamedStyles(); }
    const char *SCI_METHOD NameOfStyle(int style) override { return lexer->NameOfStyle(style); }
    const char *SCI_METHOD TagsOfStyle(int style) override { return lexer->TagsOfStyle(style); }
    const char *SCI_METHOD DescriptionOfStyle(int style) override { return lexer->DescriptionOfStyle(style); }
    const char *SCI_METHOD GetName() override { return lexer->GetName(); }
    int SCI_METHOD GetIdentifier() override { return lexer->GetIdentifier(); }
    const char *SCI_METHOD PropertyGet(const char *key) override { return lexer->PropertyGet(key); }
};

} // namespace

ILexer5 *with_off(ILexer5 *lexer) { return new OffLexer(lexer); }
