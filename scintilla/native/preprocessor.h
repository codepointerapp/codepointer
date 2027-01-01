// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 Diego Iastrubni <diegoiast@gmail.com>

#pragma once

// The styles of the lexer "cpp" have this bit too in text that is turned off.
constexpr int OFF_STYLE = 0x40;

// Owns the lexer "cpp" that it gets, and adds OFF_STYLE to what "#if 0" turns off.
Scintilla::ILexer5 *with_off(Scintilla::ILexer5 *lexer);
