# Languages

Each `.ini` file here describes one language for the code editor: which files belong to it, its keywords, how it writes
comments, and which lexer colours it. This page is all you need to change a language or add one.

CodePointer has the most common languages built in, and runs without these files. They are for two things:

- a language that is not built in, such as Haskell or Fortran;
- a newer version of a language for an older program, for example with a new keyword.

Take only the files you need: some languages use the same names, see [below](#files-of-two-languages).

## Try a file

1. Put the file in `~/.config/codepointer/languages`. On Windows that is
   `C:\Users\<you>\.config\codepointer\languages`. Create the folder if it is not there.
2. Start CodePointer again. The files are only read at the start.
3. Open **View > Output Panel**. It names the folder, each file that was loaded, and why a file was not.

## Example

```toml
name = "Example"
version = "1.0.0"
author = "Your Name"
email = "you@example.com"
copyright = "Copyright (c) 2027 Your Name"
license = "MIT"
lexer = "cpp"
files = ["*.example", "*.exm", "Examplefile"]
keywords = [
    """
    break continue else for function if return while
    """,
    "bool int string",
]

[comments]
line = "//"
open = "/*"
close = "*/"
```

## Format

The files are [TOML](https://toml.io), in UTF-8. The name of the file does not matter, but it has to end with `.ini`. A
`#` starts a comment. Fields that are not listed here are ignored. Fields of the main part have to stand above
`[comments]`.

| Field | Needed | Value | Without it |
| --- | --- | --- | --- |
| `name` | yes | text | |
| `version` | yes | text, three numbers | |
| `author`, `email`, `copyright`, `license` | only for files here | text | |
| `lexer` | yes | text, one of the lexers below | |
| `files` | yes | list of texts | |
| `keywords` | no | list of texts | no keywords |
| `any_case` | no | `true` or `false` | `false` |
| `preprocessor` | no | `true` or `false` | `false` |
| `[comments]` `line` | no | text | no line comments |
| `[comments]` `open`, `close` | no, but both or none | text | no block comments |

### `name`

The name of the language. It also decides what the file replaces: a file takes the place of the language with the same
name, where capital letters make no difference. So do not change the name of a language that exists.

### `version`

Three numbers, as in `"1.2.0"`. Raise it with every change. The numbers are compared one by one, so `1.10.0` is newer
than `1.9.0`. Forms such as `1.2`, `v1.2.0` or `1.2.0-beta` are refused.

When a file and the program have the same language, the higher version is used. With the same version it is the file.

### `author`, `email`, `copyright` and `license`

Who wrote the file, and under which license others may use it. The program does not read them, so a file of your own
works without them. The files here need all four, and their license is `MIT`.

### `lexer`

The part of the program that knows the grammar and gives the colours. A file cannot bring its own, so a new language
takes the lexer of the most similar one, see [Lexers](#lexers). With a name that is not there the text has no colours,
and the Output panel says so.

### `files`

The files of the language, by name. Capital letters make no difference.

- `"*.rs"`: every file that ends with `.rs`.
- `"Makefile"`: a file with exactly this name.
- `".env.*"`: every file that starts with `.env.`.

A name can have one `*`. Names that do not start with `*` go first: `CMakeLists.txt` is CMake, also when another language
has `*.txt`. If two languages have the same name here, the one from your folder is used.

#### Files of two languages

| Name | Languages |
| --- | --- |
| `*.bas` | FreeBASIC, PowerBASIC, Visual Basic |
| `*.e` | Eiffel, Specman e |
| `*.m` | Objective-C (in "C and C++"), MATLAB, Octave |
| `*.mac` | Ansys APDL, Maxima |

CodePointer guesses the language from the text, by the comments and the keywords of each. When it is not sure, a banner
above the text lets you choose. The choice is kept with the tab. **View > Language** changes it later.

### `keywords`

A list of word lists. Each text in it is one list, with spaces or new lines between its words; use `"""` for a long one.

What each list is for depends on the lexer, see [Lexers](#lexers), and their order matters. To leave one out but fill a later one, write `""`
in its place. The words are also offered as completions while typing.

### `any_case`

`true` for a language where `SELECT` and `select` are the same. Write the keywords in small letters. A word that is begun
in capital letters is then completed in capital letters. It does not change the colours: those are up to the lexer.

### `preprocessor`

`true` for a language with `#if` as in C. What `#if 0` or `#if false` turns off then looks like a comment. It only works
with the lexer `cpp`.

### `[comments]`

What **Toggle Line Comment** (Ctrl+/) and **Toggle Block Comment** (Ctrl+Shift+/) write. The editor adds the space
between the sign and the text. Leave out what the language does not have:

- `line`: starts a comment that ends with the line, such as `//`, `#` or `rem`.
- `open` and `close`: stand around a block, such as `/*` and `*/`.

With only one kind, both commands use that one. These signs do not change the colours: the lexer knows its own.

## The index

`index.ini` is not a language. It lists every language here with its name, version and file, so that a program can find
out what is new without reading all files:

```toml
[rust]
name = "Rust"
version = "1.0.0"
file = "rust.ini"
```

Do not edit it: `bash languages/index.sh` writes it from the other files.

## Lexers

The code editor is built on [Scintilla](https://www.scintilla.org), and its lexers come from
[Lexilla](https://www.scintilla.org/Lexilla.html), the library of lexers that belongs to it. The one exception is
`blood`, which Lexilla does not have: it is part of CodePointer.

### Available lexers

The names to use in `lexer`, with the keyword lists they take, in order. These are for the languages that are built in:

| Lexer | For | Keyword lists |
| --- | --- | --- |
| `asm` | Assembler. Comments start with `;` | CPU instructions, FPU instructions, registers, directives, directive operands, extended instructions, directives that start a fold, directives that end a fold |
| `bash` | Shell scripts | keywords |
| `batch` | Batch files of Windows | internal commands, external commands |
| `blood` | Blood | keywords, types |
| `cmake` | CMake | commands, parameters, your own |
| `cpp` | C, C++ and languages that look like them, such as Java, C#, JavaScript, TypeScript and Go | keywords, second keywords such as types, keywords in documentation comments, global classes and types, preprocessor definitions, markers such as TODO |
| `css` | CSS, SCSS and Less | CSS1 properties, pseudo-classes, CSS2 properties, CSS3 properties, pseudo-elements, browser properties, browser pseudo-classes, browser pseudo-elements |
| `dart` | Dart | keywords, second keywords, third keywords, types |
| `diff` | Patches | none |
| `html` | HTML, with the scripts in it | elements and attributes, JavaScript, VBScript, Python, PHP, SGML and DTD |
| `json` | JSON | keywords, JSON-LD keywords |
| `lua` | Lua | keywords, basic functions, string/table/math functions, coroutine/I/O/system functions, then four of your own |
| `make` | Makefiles | none |
| `markdown` | Markdown | none |
| `pascal` | Pascal and Delphi | keywords |
| `perl` | Perl | keywords |
| `powershell` | PowerShell | commands, cmdlets, aliases, functions, your own, keywords in documentation comments |
| `props` | Settings with `key = value` lines: INI, `.properties`, `.desktop` | none |
| `python` | Python | keywords, other names to highlight |
| `ruby` | Ruby | keywords |
| `rust` | Rust | keywords, types, other keywords, then four of your own |
| `sql` | SQL | keywords, database objects, PLDoc, SQL*Plus, then four of your own |
| `toml` | TOML | keywords |
| `xml` | XML and formats made of it, such as SVG | as `html`, but normally none |
| `yaml` | YAML | keywords |
| `zig` | Zig | keywords, second keywords, third keywords, types |

These are needed less often, and their languages are only files:

| Lexer | For | Keyword lists |
| --- | --- | --- |
| `a68k` | Motorola 68000 Assembler | CPU instructions, registers, directives, extended instructions, comment special words, Doxygen keywords |
| `abaqus` | Abaqus | processors, commands, slash commands, star commands, arguments, functions |
| `abl` | OpenEdge ABL | primary keywords and identifiers, keywords that opens a block, only when used to begin a syntactic line, keywords that opens a block anywhere in a syntactic line, task marker, END MODIFY START TODO |
| `ada` | Ada | keywords |
| `apdl` | Ansys APDL | processors, commands, slash commands, star commands, arguments, functions |
| `as` | Assembler. Comments start with `#` | CPU instructions, FPU instructions, registers, directives, directive operands, extended instructions, directives4Foldstart, directives4Foldend |
| `asciidoc` | AsciiDoc | none |
| `asn1` | ASN.1 | keywords, attributes, descriptors, types |
| `asy` | Asymptote | primary keywords and identifiers, secondary keywords and identifiers |
| `au3` | AutoIt | keywords, functions, macros, sent keys, pre-processors, special, expand, UDF |
| `ave` | ArcView Avenue | six lists, the first for the keywords |
| `avs` | AviSynth | keywords, filters, plugins, functions, clip properties, user defined functions |
| `baan` | Baan | Baan & BaanSQL reserved keywords, Baan standard functions, Baan functions abridged, Baan main sections, Baan sub sections, predefined variables, predefined attributes, enumerates |
| `bib` | BibTeX | entry names |
| `blitzbasic` | BlitzBasic | BlitzBasic keywords, user1, user2, user3 |
| `bullant` | Bullant | keywords |
| `caml` | OCaml | keywords, keywords2, optional, keywords3, optional |
| `cil` | .NET IL | primary CIL keywords, metadata, opcode instructions |
| `clarion` | As `clarionnocase`, but capital letters matter | Clarion keywords, compiler directives, built-in procedures and functions, runtime expressions, structure and data types, attributes, standard equates, reserved words (labels), reserved words (procedure labels) |
| `clarionnocase` | Clarion | Clarion keywords, compiler directives, built-in procedures and functions, runtime expressions, structure and data types, attributes, standard equates, reserved words (labels), reserved words (procedure labels); in capital letters |
| `COBOL` | COBOL | A keywords, B keywords, extended keywords |
| `coffeescript` | CoffeeScript | keywords, secondary keywords, unused, global classes |
| `conf` | Apache Configuration | directives, parameters |
| `cppnocase` | As `cpp`, for a language where capital letters make no difference | primary keywords and identifiers, secondary keywords and identifiers, documentation comment keywords, global classes and typedefs, preprocessor definitions, task marker and error marker keywords |
| `csound` | Csound | opcodes, header statements, user keywords |
| `d` | D | primary keywords and identifiers, secondary keywords and identifiers, documentation comment keywords, type definitions and aliases, keywords 5, keywords 6, keywords 7 |
| `dataflex` | DataFlex | keywords, scope open, scope close, operators |
| `DMAP` | Nastran DMAP | primary keywords and identifiers, intrinsic functions, extended and user defined functions |
| `DMIS` | DMIS | DMIS major words, DMIS minor words, unsupported DMIS major words, unsupported DMIS minor words, keywords for code folding start, corresponding keywords for code folding end |
| `ecl` | ECL | keywords |
| `edifact` | EDIFACT | none |
| `eiffel` | Eiffel | keywords |
| `eiffelkw` | As `eiffel`, but folds by keywords and not by indentation | keywords |
| `erlang` | Erlang | Erlang reserved words, Erlang BIFs, Erlang preprocessor, Erlang module attributes, Erlang documentation, Erlang documentation macro |
| `errorlist` | The output of compilers | none |
| `escript` | POL eScript | primary keywords and identifiers, intrinsic functions, extended and user defined functions |
| `escseq` | Text with the colour codes of a terminal | none |
| `f77` | Fortran 77 | primary keywords and identifiers, intrinsic functions, extended and user defined functions |
| `fcST` | Structured Text | keywords, types, functions, FB, local variables, local pragmas |
| `flagship` | FlagShip | keywords commands, std library functions, procedure, return, exit, class (oop), Doxygen keywords |
| `forth` | Forth | control keywords, keywords, definition words, prewords with one argument, prewords with two arguments, string definition keywords |
| `fortran` | Fortran | primary keywords and identifiers, intrinsic functions, extended and user defined functions |
| `freebasic` | FreeBASIC | FreeBasic keywords, FreeBasic preprocessor keywords, user defined 1, user defined 2 |
| `fsharp` | F# | standard language keywords, core functions, including those in the FSharp.Collections namespace, built-in types, core namespaces, modules, optional, optional |
| `gap` | GAP | keywords 1, keywords 2, keywords 3 (unused), keywords 4 (unused) |
| `gdscript` | GDScript | keywords, highlighted identifiers |
| `gui4cli` | Gui4Cli | globals, events, attributes, control, commands; in capital letters |
| `haskell` | Haskell | keywords, FFI, reserved operators |
| `hollywood` | Hollywood | Hollywood keywords, Hollywood standard API functions, Hollywood plugin API functions, Hollywood plugin methods |
| `ihex` | Intel HEX | none |
| `indent` | Text that only folds by its indentation | none |
| `inno` | Inno Setup | sections, keywords, parameters, preprocessor directives, Pascal keywords, user defined keywords |
| `julia` | Julia | primary keywords and identifiers, built in types, other keywords, built in functions |
| `kix` | KiXtart | commands, functions, macros |
| `kvirc` | KVIrc Script | primary, function keywords |
| `latex` | LaTeX | none |
| `lisp` | Lisp and Scheme | functions and special operators, keywords |
| `literatehaskell` | Literate Haskell | keywords, FFI, reserved operators |
| `lot` | MPT Log | none |
| `lout` | Lout | predefined identifiers, predefined delimiters, predefined keywords |
| `magiksf` | Magik | accessors (local, global, self, super, thisthread), pragmatic (pragma, private), containers (method, block, proc), flow (if, then, elif, else), characters (space, tab, newline, return), fold containers (method, proc, block, if, loop) |
| `matlab` | MATLAB | keywords |
| `maxima` | Maxima | none |
| `metapost` | MetaPost | MetaPost, MetaFun |
| `mmixal` | MMIX Assembler | operation codes, special register, predefined symbols |
| `modula` | Modula-3 | keywords, reserved identifiers, operators, pragmas, escape codes, Doxygen keywords |
| `mssql` | T-SQL | statements, data types, system tables, global variables, functions, system stored procedures, operators |
| `mysql` | MySQL | major keywords, keywords, database objects, functions, system variables, procedure keywords, user keywords 1, user keywords 2, user keywords 3 |
| `nim` | Nim | keywords |
| `nimrod` | The old name of Nim; `nim` is newer | keywords |
| `nix` | Nix | keywords 1, keywords 2, keywords 3, keywords 4 |
| `nncrontab` | nnCron | section keywords and Forth words, nnCrontab keywords, modifiers |
| `nsis` | NSIS | functions, variables, labels, user defined |
| `octave` | Octave | keywords |
| `opal` | Opal | keywords, sorts |
| `oscript` | OScript | keywords and reserved words, literal constants, literal operators, built-in value and reference types, built-in global functions, built-in static objects |
| `phpscript` | PHP without the HTML around it; `.php` files need `html` | PHP keywords, as the fifth list; the others stay empty |
| `PL/M` | PL/M | keywords |
| `po` | Gettext | none |
| `pov` | POV-Ray | language directives, objects & CSG & appearance, types & modifiers & items, predefined identifiers, predefined functions, user defined 1, user defined 2, user defined 3 |
| `powerbasic` | PowerBASIC | keywords |
| `powerpro` | PowerPro | keyword list 1, keyword list 2, keyword list 3, keyword list 4 |
| `ps` | PostScript | PS Level 1 operators, PS Level 2 operators, PS Level 3 operators, RIP-specific operators, user-defined operators |
| `purebasic` | PureBasic | PureBasic keywords, PureBasic preprocessor keywords, user defined 1, user defined 2 |
| `r` | R | language keywords, functions from base-priority R packages, functions from recommended-priority R packages |
| `raku` | Raku | keywords and identifiers, functions, types basic, types composite, types domain-specific, types exception, adverbs |
| `rebol` | REBOL | keywords |
| `registry` | Windows Registry | none |
| `sas` | SAS | macro keywords, block keywords, macro functions, statements |
| `scriptol` | Scriptol | keywords |
| `sinex` | SINEX | SNX |
| `smalltalk` | Smalltalk | special selectors |
| `SML` | Standard ML | keywords, keywords2, keywords3 |
| `sorcins` | Sorcus assembler | command, parameter, constant |
| `specman` | Specman e | primary keywords and identifiers, secondary keywords and identifiers, sequence keywords and identifiers, user defined keywords and identifiers, unused |
| `spice` | SPICE | keywords, keywords2, keywords3 |
| `srec` | Motorola S-Record | none |
| `stata` | Stata | language keywords, types |
| `TACL` | HPE TACL | builtins, labels, commands |
| `tads3` | TADS 3 | TADS3 keywords, user defined 1, user defined 2, user defined 3 |
| `TAL` | HPE TAL | keywords, builtins |
| `tcl` | Tcl | TCL keywords, TK keywords, iTCL keywords, tkCommands, expand, user1, user2, user3, user4 |
| `tcmd` | Take Command | internal commands, aliases |
| `tehex` | Tektronix HEX | none |
| `tex` | Plain TeX and ConTeXt | TeX, eTeX, pdfTeX, Omega, ConTeXt Dutch, ConTeXt English, ConTeXt German, ConTeXt Czech, ConTeXt Italian, ConTeXt Romanian |
| `troff` | Troff | predefined requests, flow control requests/commands with conditionals, flow control requests/commands without conditionals, requests and commands, initiating ignore blocks, requests and commands with end-macros |
| `txt2tags` | txt2tags | none |
| `vb` | Visual Basic | keywords, user1, user2, user3 |
| `vbscript` | VBScript | keywords, user1, user2, user3 |
| `verilog` | Verilog and SystemVerilog | primary keywords and identifiers, secondary keywords and identifiers, system tasks, user defined tasks and identifiers, documentation comment keywords, preprocessor definitions |
| `vhdl` | VHDL | keywords, operators, attributes, standard functions, standard packages, standard types, user words |
| `visualprolog` | Visual Prolog | major keywords (class, predicates, ...), minor keywords (if, then, try, ...), directive keywords without the '#' (include, requires, ...), documentation keywords without the '@' (short, detail, ...) |
| `x12` | X12 EDI | none |

"Your own" lists have no fixed meaning: you choose the words.

These are all the lexers of Lexilla 5.6.0. Two of them have another name here: `hypertext` is `html`, and `makefile` is
`make`. `tex` and `metapost` give comments no colour.

## Send a change

- **To change a language,** edit its file and raise its `version`.
- **To add one,** copy the file of a similar language, and give it its own `name` and the version `1.0.0`. Put your
  own name and email in it.

Try the file as described above, run `bash languages/index.sh`, then send the file and the index. You do not have to
change the code.

When the language is built in too, the same change goes there when yours is merged, and a test compares the two: it
fails until both are the same.
