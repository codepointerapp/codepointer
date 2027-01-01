# Languages

Each `.ini` file here describes one language for the code editor: which files belong to it, its keywords, how it writes
comments, and which lexer colours it. This page is all you need to change a language or add one.

CodePointer has the same languages built in, so it runs without these files. They are for giving an older version of
the program newer languages, for example with a new keyword.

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

These are all the lexers in CodePointer, and the names to use in `lexer`, with the keyword lists they take, in order:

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

"Your own" lists have no fixed meaning: you choose the words.

### Lexers that are not included

Lexilla 5.6.0 also has the lexers below. They are not in CodePointer, and an ini file cannot turn them on: one has to be
built into the program first. If you need one, open an issue and give its name.

`a68k`, `abaqus`, `abl`, `ada`, `apdl`, `as`, `asciidoc`, `asn1`, `asy`, `au3`, `ave`, `avs`, `baan`, `bib`,
`blitzbasic`, `bullant`, `caml`, `cil`, `clarion`, `clarionnocase`, `COBOL`, `coffeescript`, `conf`, `cppnocase`,
`csound`, `d`, `dataflex`, `DMAP`, `DMIS`, `ecl`, `edifact`, `eiffel`, `eiffelkw`, `erlang`, `errorlist`, `escript`,
`escseq`, `f77`, `fcST`, `flagship`, `forth`, `fortran`, `freebasic`, `fsharp`, `gap`, `gdscript`, `gui4cli`,
`haskell`, `hollywood`, `hypertext`, `ihex`, `indent`, `inno`, `julia`, `kix`, `kvirc`, `latex`, `lisp`,
`literatehaskell`, `lot`, `lout`, `magiksf`, `makefile`, `matlab`, `maxima`, `metapost`, `mmixal`, `modula`, `mssql`,
`mysql`, `nim`, `nimrod`, `nix`, `nncrontab`, `nsis`, `octave`, `opal`, `oscript`, `phpscript`, `PL/M`, `po`, `pov`,
`powerbasic`, `powerpro`, `ps`, `purebasic`, `r`, `raku`, `rebol`, `registry`, `sas`, `scriptol`, `sinex`,
`smalltalk`, `SML`, `sorcins`, `specman`, `spice`, `srec`, `stata`, `TACL`, `tads3`, `TAL`, `tcl`, `tcmd`, `tehex`,
`tex`, `troff`, `txt2tags`, `vb`, `vbscript`, `verilog`, `vhdl`, `visualprolog`, `x12`

## Send a change

- **To change a language,** edit its file and raise its `version`.
- **To add one,** copy the file of a similar language, and give it its own `name` and the version `1.0.0`. Put your
  own name and email in it.

Try the file as described above, run `bash languages/index.sh`, then send the file and the index. You do not have to change the code. When it is merged, the same change goes
into the languages that are built in, and a test compares the two: it fails until both are the same.
