# CodePointer (Blood port)

CodePointer rebuilt in Blood, with the `ui` package of Blood as its toolkit. This is an experiment,
and not official version (yet? it tries to follow my phylosophy - smaller footprint, and faster).

Blood is a new language, which aims to provide fast compilation and runtime. Its in early
development. Read more on its home page https://blood-lang.org/.

![Codepointer - blood rewrite, on windows](codepointer-blood.png)

Download the build : https://github.com/codepointerapp/codepointer/releases/tag/blood-dev-4

## Features

1. I am aiming for native look and feel on each platform.
    1. On windows - mica support
    1. Light/dark theme autodeteced.
2. Code editor facilities:
    1. Basic editing commands (copy, paste, cut etc),
    1. Syntax highlighting, find replace, minimap.
    1. Makr modified line.
    1. Auto format on saving (if a formatter for your language is installed).
    1. Keep unsaved buffers on exit, and restore them.
    1. Restore cursor position, and selected text.
    1. Syntax can be updated from online repos.
    1. Completion (from language keywords+words in file - LSP will come soon)
    1. Complex splites (sideways, bottom-up - with nesting).
3. Inline preview: can preview markdown, toml/json/xml are previewed as trees.
    1. Markdown preview using github themes
    1. SVG preview
    1. XML, JSON, TOML are previewd as a treeview.
4. Search in files.
5. Project mangement:
    1. You open a dir, and `control+p` to navigate its files.
    1. In project manager, you can choose which files to show/hide.
    1. Kits - environments in which your code will run (compiler paths, environment.. etc).
    2. Build facilities, automatically detect CMake, Rust, Go, Blood.
6. Built in terminal.
7. Git support
    1. Show log current file or project .
    1. Commit, with visible diff.
    1. Create, delete and modify branche.
    1. push/pull to remotes.
8. LSP support
    1. Completion
    1. Callbacks
    1. Tooltips
    1. References
    1. Rename

## Problems with the language

Note - this is not "the next version of Codepointer", but a test of how good can
I make this application using this language. So far, I am impressed by the speed
of compilation, and the binary size (3mb download, wow). However, there are showstoppers:

1. The language is still not stable, and probably will move a lot. This means
   that each new compiler version (this port is 4 days old now, and I have seen
   3 compiler versions by now), might bring a lot of rewrites.
2. I have "vibe coded" this. Claude creatd horrible code, and I spent 8 hours
   instructing it how to re-write it. The main page of the language shows demos,
   but I have not easily (?) found documentation about the syntax and how
   the UI works (its a immediate UI, more or less).
3. No Windows ARM support. No Linux ARM support. Not FreeBSD support.
4. UI: no i18n. I have seen 3rd parties.
5. UI: no CTL. Arabic, Hebrew, CJK, Hindy are not supported, so users of those
   languages cannot use the UI (it will be needed for writing the code, trust me).
6. UI: Missing widgets. The code is reddled with forks of standard controls
   since the official ones do not contain some feature (background color, accelerator
   proper srollbars etc). This is by FAR THE WORST THING.
7. UI: UI has no accesability yet.
8. UI: does not even try to look native.
9. Training of agent on this kind of lanaguge is .. non existant. .. so this type of
   code is generated. This is an unmaintaniable mess:

```
   if t.preview.page[i].look is .Row { .. } && !(i + 1 < t.preview.page.len() && t.preview.page[i + 1].look is .Row { .. }) { gap(mut v, "after$i", w, 12.0) }`
```
10. Lack of runtime code dispatching. The language is designed to do lots of work
    on compile time. But, on GUI programming, when loading 3rd party plugins (yes,
    its planned) - you need runtime dispatching - a virtual table. Code does
    workaround it now. But I am not confident of this being scalable.
11. Basic windowing "Stuff" is missing. Things like maximized state. I fixed that
    on windows by using Windows API. But, this is not something I should be doing
    as an application developer.
12. No native file dialogs. On linux - you get nothing. And on windows, when you use
    the native ones - the main loop of the application is locked.

I am not giving up on this, just giving it lower priority. I will update this port
once in a while, but the main branch will be the next realase.

Still - impressive work, I have been able to instruct an agent to create an IDE,
that compares to the official one I am developing in a few days. I am also impressed
of the speed - and how bad Qt actually is, even loading the full list of files
on Qt is a complete pain. Here - poof, it just loads.

## Build

Needs Blood 0.0.28 and wgpu-native, which has to be in `/usr/local`: `packaging/linux/wgpu.sh` installs it there, with
a C compiler that finds it. `BLOOD_CC` names that one.

The code editor is Scintilla, and litehtml lays out the preview of Markdown. Both are C++. Their scripts download and
build them with `clang++`, or with what `CXX` names; they have to run once, and do nothing when nothing has changed.

    packaging/linux/wgpu.sh
    scintilla/build.sh
    litehtml/build.sh
    export BLOOD_CC=/usr/local/bin/wgpu-clang
    blood build codepointer.ce.main --dev -o build/codepointer-ce
    blood test scintilla
    blood test litehtml
    blood test app

Run it with files or a folder: `build/codepointer-ce FOLDER FILE...`. A folder opens as a project.
The data folder is `~/.codepointer-ce/` (settings.ini and backups/).
Changes that are not saved on exit are kept there, and come back with a banner that can restore the file on disk.

There are three flavors, each with its own name, tint, icon and data folder:

| Flavor | Entry | Data folder |
|---|---|---|
| dev | `codepointer.main` | `~/.codepointer-dev/` |
| CE, the community edition | `codepointer.ce.main` | `~/.codepointer-ce/` |
| official | `codepointer.official.main` | `~/.codepointer/` |

    blood build codepointer.ce.main --release -o build/codepointer-ce

`--dev` and `--release` only choose how much is optimised; they do not change the flavor.

Pictures without a screen, of a window in a given state (see the steps in `app/shot.blood`):

    blood build codepointer.shot.main --dev -o build/shot
    build/shot FOLDER "md find" --headless-render out.png --frames 4

### Windows

Needs LLVM (`clang++`), Visual Studio with its C++ tools and Windows SDK, and Git, whose Bash runs the scripts.
wgpu-native and `BLOOD_CC` are not needed. In PowerShell:

    & "C:\Program Files\Git\bin\bash.exe" scintilla/build.sh
    & "C:\Program Files\Git\bin\bash.exe" litehtml/build.sh
    blood build codepointer.main --dev -o build/codepointer-dev.exe

The scripts write `scintilla/lib/cpscintilla.lib` and `litehtml/lib/cplitehtml.lib`. When one fails:

- `clang++: command not found`: LLVM is not in PATH. The script also looks in `C:\Program Files\LLVM\bin`, where the
  installer of LLVM puts it. For another place, add its `bin` folder to PATH.
- `expected class name` at `std::runtime_error`, in `CellBuffer.h` or `Document.h`: a file in `scintilla/native/`
  includes the headers of Scintilla without `#include <stdexcept>` before them. They use it but do not include it,
  and the C++ library of Microsoft does not bring it in by itself. Fix the file in `native/`, not the one in
  `download/`, which is not in the repo.
- To build all of it again, delete `scintilla/lib/stamp`. To download it again too, delete `scintilla/download/`.
  The same goes for `litehtml/`.

## Keys

The menus show the shortcuts. Those of Git are two keys, Ctrl+G and then a letter: C commits, A amends the last commit, D
shows the changes of the file, F its log and L that of the project, and R reverts the file. After Ctrl+G a list shows
them, and Escape leaves it. Ctrl+L goes to a line.

Ctrl+Shift+P opens the command palette, which lists every command of the menus with its shortcuts. Type a part of a
name, as "save as", the first letters of its words, or a shortcut, as "alt+left", and press Enter.
"+r" is short for "ctrl+r".

The code editor can have several cursors, with the keys of VS Code. Ctrl+D selects the word, and each time after that also
the next place where it is; Ctrl+Shift+L selects all of them, up to 2000. Ctrl+Alt+Up and Ctrl+Alt+Down add a cursor in
the next line, Alt and a click adds one there or takes it away, and Shift+Alt with the mouse selects a rectangle. What is
copied from several cursors goes back to as many, a line for each. Escape leaves only the main one. Moving lines,
comments and Replace are for the main one too.

## Changes and terminals

Changes of Git are shown in the code editor. Those of a commit with several files show only the names of the files at
first; Alt+0 folds them again, and Alt+Shift+0 unfolds all. Two clicks on a line open the file there, as it is now.

"+ New", beside the tabs of the terminals, opens another one with the default shell. Held down, or clicked with the right
button, it lists the shells, and the one you choose is the default from then on. The list is a line in the settings of
the terminal, `name = program arguments; ...`, with quotes around a path with spaces. An empty one is filled in with the
shells that are found. Ctrl+W closes a terminal whose program has ended; one that runs gets that key itself.

## Keys on a Mac

Where this page says Ctrl, a Mac has Cmd, and Option is its Alt. macOS keeps some keys to itself, so these differ there:
Control+Tab and Control+Shift+Tab change the tab, Control+Space opens the completion, and Cmd+Option+F replaces. In a
terminal the Control key belongs to the program, and Cmd+C and Cmd+V copy and paste.

## Language servers

The editor starts the language server of a file by itself when it is installed: `clangd`, `rust-analyzer`, `gopls`,
`pylsp`, Blood's own and some more, see `app/plugins/LSP/servers.blood`. Their errors and warnings are
underlined, marked beside the line numbers and listed in the Issues panel; the mouse over the number of a line shows its
text. They are asked while you type, so the file need not be saved. What they know also completes words, and the members
after `.`, `->` or `::`. The mouse on a name shows what it is, and F12 or a click with Ctrl goes where it is defined.
Shift+F12 lists every place where it is used.
F2 gives it another name everywhere in the project at once, also in files that are not open. The changed files are saved,
except for open ones that had other unsaved changes.
Alt+Enter on an error lists the fixes that the server has for it.
While the arguments of a function are typed, its parameters are shown above the line; Ctrl+Shift+Space shows them again.
The Project panel tells what a server is doing: `rust-analyzer` may load a big project for a minute before it
finds anything. All that they say is in "View > Language Server Log". Others, or other arguments, go into
`~/.config/codepointer/lsp-servers.ini`:

    [clangd]
    program = "clangd"
    arguments = ["--compile-commands-dir=${build_directory}", "--background-index"]
    [clangd.languages]
    c = "c"
    cpp = "cpp"
    [clangd.options]
    fallbackFlags = ["-std=c++20"]

The options are what the server takes as `initializationOptions`. A section replaces the server of the program with the
same name, with its options too: see `app/plugins/LSP/servers.blood` for those of `rust-analyzer`. "Project > Restart Language Servers" reads the file again.

## Packages

A push to `codepointer-blood` builds an AppImage, a Windows installer (MSI) and a macOS disk image of the CE flavor on GitHub
(`.github/workflows/build.yml`). They are the artifacts of the run. The scripts are in `packaging/`.
On Linux, `packaging/linux/appimage.sh PROGRAM OUTPUT` makes the AppImage, and on
Windows `packaging/windows/msi.sh` makes the installer, with WiX 5. Nothing is signed with a certificate, so
Windows and macOS warn at the first start.

The MSI installs for one user and needs no administrator. For all users, run
`msiexec /i NAME.msi MSIINSTALLPERUSER=""` as administrator. The installers before it were not MSI: remove such a one first.

The version is the tag that is built, or else the start of the SHA-1 of the commit: `packaging/version.sh` writes it into
`app/version.blood` there. Every other build is "dev".

For a release, push a tag that starts with `blood-`, such as `blood-0.1.0`. When the three packages are built, they are
attached to a draft on the releases page of GitHub, which is then published by hand.

On Linux, "Install Desktop File" in the Help menu puts a program that no package has installed into the menu of the
desktop.

## Parts

- `app/`: everything of the app. One rule holds it together: `app.blood` is the state, `update.blood`
  changes it, `draw.blood` only draws it, and `host.blood` runs the programs.
- `app/plugins/`: a folder for each plugin, with the names of the main IDE where it has the same one. A folder is
  not a package, and not a part of a name either: `app/plugins/git/gitui.blood` is `codepointer.gitui`. The
  `draw.blood` of a plugin goes on with the `codepointer.draw` of `app/draw.blood`, and its tests with those of
  `app/core_tests.blood` and `app/window_tests.blood`.

  | Folder | What is in it | In the settings |
  |---|---|---|
  | `ProjectManager` | projects, tasks, kits, issues, Quick Open, Find in Files | Projects, Find in Files, Build and Run |
  | `git` | the Git panel, and the tab to commit in | Git |
  | `Terminal` | the terminals | Terminal |
  | `texteditor` | documents and the ends of their lines, the find form, the minimap, the previews | Text Editor |
  | `ScintillaEditor` | the code editor, in place of `QutepartEditor` | Code Editor |
  | `imageviewer` | the tab that shows a picture | Image Viewer |
  | `filebrowser` | the panel with the files of a folder | File Browser |

  What several plugins share stays in `app/`: tabs, menus, dialogs, settings.
- `app/widgets/`: what the window and the plugins are drawn with: the text widget and its text, lists, and the small
  parts (buttons, lines to type in, drop-downs, the head of a panel). No folder is a part of a name here either.
- `app/native/window.c`: what Blood cannot do yet on Windows, such as the Recycle Bin and the closed hand that moves a
  picture. Its first comment tells why each call is there, with the issue upstream where there is one.
- Blood projects (`package.blood`, `workspace.blood`) are detected. Every `pub fn main()` can be built and run.
- A folder can have several build systems. Each then has its own submenu. Those that a project file has no tasks for
  are added to what is in the file.
- Kits: scripts that set up a toolchain, in `~/.codepointer-dev/kits/`. Tasks and programs run through the chosen one.
  "Recreate Kits", in the Project menu and in the list of kits in the Project panel, looks for the toolchains and writes
  one kit for the system, one for Rust, one for Blood, and one for each C++ compiler with each Qt that was made with it.
  A kit that you changed is kept. To build this app in itself, start it once with `BLOOD_CC` set and recreate the kits,
  or put `BLOOD_CC` in the Blood kit.
- The minimap beside the text shows all lines, also folded ones, without the colours of the language.
- `scintilla/`: Scintilla without a window. `native/` is ours, with the colours for Blood; Scintilla and Lexilla are not in
  the repo. `scintilla/build.sh --update` moves to their newest versions; run the tests after it.
- `litehtml/`: litehtml, built in the same way. Blood's package `md` makes HTML of a Markdown text, litehtml says where
  each word, line and picture of it goes, and the app draws that.
- `flavors/`: the CE and official programs. `Flavor` in `app/files.blood` has what differs. The `package.blood` in
  the root is there because Blood refuses the `main` of a package that others depend on, unless the root names it.
- `vendor/desktop`: a copy of Blood's package `ui.desktop` (MIT), for the file dialogs of the system. Its code is not
  changed, only its name. It is here because Blood 0.0.28 does not build it on Windows as a package from outside: its C
  file includes `intrin.h` of LLVM, which has inline assembly. All other packages of Blood are downloaded by `blood`.

## Limits

- Files and projects are chosen in the dialogs of the system, unless "Use native dialogs" is off in the settings.
  The toolkit has none on Linux, so there the app shows its own. While a dialog of the system is open the app
  stands still, also what a terminal or a build writes.
- A new file, and an empty one whose name tells no language, opens in the plain editor; View > Code Editor changes it.
- A picture that is larger than its tab is moved with the left button. The mouse is a closed hand meanwhile, but only on
  Windows: Blood has no such shape (https://github.com/anomalyco/blood/issues/3251), so elsewhere it is a pointing finger.
- No fallback fonts: Chinese, for example, shows as boxes. No input method on Wayland.
- No slanted letters: they are told by the colour in the Markdown page.
- Used mostly on Linux. On Windows it builds and starts, but 8 tests of `app` fail there.
