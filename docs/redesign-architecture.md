# CodePointer: architecture, module reference and redesign guide

Snapshot: branch `version-names-updates`, commit `239f9dd`, written 2026-12-28.
Scope: everything a re-implementation in another UI toolkit must reproduce to reach
100% feature parity, plus the defects found while reading the code.

The UI toolkit and the plugin/MDI host framework are deliberately not described here.
Where the code relies on them, this document states the required behaviour in neutral
terms.

Line references use `path:line` and point at the code in this snapshot.

---

## 1. Product summary

CodePointer is a desktop IDE for local development (C/C++, Rust, Go, Python and more). It
is a multi-document editor with a project system, a build/run pipeline with compiler-issue
parsing, language-server (LSP) integration, git integration, an embedded terminal and
several viewers (image, hex, previews).

Shipped on Linux (AppImage, tarball, Flatpak), Windows (installer), FreeBSD, and macOS
(built in CI, not packaged).

---

## 1.1 Build variants: logo, tint and identity

The build selects one of three variants with the CMake cache variable `BUILD_VERSION`
(`DEV`, `CE` or `OFFICIAL`). **`DEV` is the default**: the cache variable is set to `DEV` when it
is first configured. Any other value that is not `DEV` or `CE` selects `OFFICIAL`. Each variant
changes the program name, the binary name, the icon set and the accent colour (the "tint").
Source: `CMakeLists.txt:18-32` and `CMakeLists.txt:386-394`.

| Variant (`BUILD_VERSION`) | Binary | App name (`CODEPOINTER_APP_NAME`) | Icon files | Icon colour | Palette tint (`help_plg.cpp:265-273`) | Compile flag |
|---|---|---|---|---|---|---|
| `DEV` (default) | `codepointer-dev` | `codepointer-dev` | `codepointer-dev.svg`, `.ico` | yellow `#FFC107` | Highlight `#FFC107`, highlighted text white | `BUILD_DEV` |
| `CE` (community edition) | `codepointer-ce` | `codepointer-ce` | `codepointer-ce.svg`, `.ico` | blue `#4a7ed1` (accent `#6ba8ff`) | none: the palette is not changed | `BUILD_CE` |
| `OFFICIAL` | `codepointer` | `codepointer` | `codepointer.svg`, `.ico` | green `#41cd52` | Highlight `#44aa44`, highlighted text white | `BUILD_OFFICIAL` |

Notes:
- The app name is also the name of the private data folder (section 6.0): `~/.codepointer-dev/`
  for a `DEV` build, `~/.codepointer-ce/` for `CE`, and `~/.<app name>/` for `OFFICIAL`. Each
  variant therefore keeps its own settings, session and backups. The window title and the About
  dialog use the app name.
- The variant sets the binary suffix (`-dev`, `-ce`, none), the desktop file, AppStream
  metadata, and the icon name. Icon files are copied into the build folder
  (`CMakeLists.txt:353-354`).
- The version string gets the same treatment: a `DEV` build reports `<version>-dev` when no
  tag or commit is set (`CMakeLists.txt:65`).
- The macOS bundle records the variant as `CODEPOINTER_BUILD_FLAVOUR` (`CMakeLists.txt:475`).
- The "tint" is a palette change. It sets the selection and highlight colours that the
  active-window app-menu button and selected items use (see section 4.M3). It is not a
  change to the logo colours alone.
- A separate debug-only build flag, `DEBUG_UPDATES`, adds a "Debug check for updates" Help
  entry. It is unrelated to `BUILD_VERSION`.
- Update checks are disabled at build time with `CODEPOINTER_DISABLE_UPDATES` (Flatpak).
  This is also separate from the variant.

A redesign must reproduce all three variants: the same logo set per variant, the same
tint per variant, the same binary and app naming, and the same behaviour per variant (the
tint on DEV and OFFICIAL; no tint on CE).

---

## 2. Architecture overview

```
+--------------------------------------------------------------------------+
| Shell        app window, docks, MDI tab host, split panes, menus,        |
|              toolbars, command palette, banners, welcome screen          |
+--------------------------------------------------------------------------+
| Plugin host  plugin registry, enable/disable, per-plugin settings,       |
|              command bus (priority dispatch), context-menu collection,    |
|              document (client) open routing by file extension/score      |
+--------------------------------------------------------------------------+
| Feature      Editor host · Viewers · Project/Build · LSP · CTags ·       |
| plugins      Formatter · Git · Terminal ·                                 |
|              Help/Updates · Split tabs · File browser                    |
+--------------------------------------------------------------------------+
| Editor core  Document wrapper (qmdiEditor) over one editor component     |
|              behind an interface (section 4.M5). Feature list: 4.M7.     |
+--------------------------------------------------------------------------+
| Services     LSP client (JSON-RPC over stdio) · ctags runner · C/C++      |
|              symbol engine · formatter runner · git CLI runner · process |
|              + PTY runner · kit detector · update checker · file watcher |
+--------------------------------------------------------------------------+
| Platform     filesystem, processes, clipboard, icon theme, app dirs,     |
|              file dialogs, styling (incl. a Windows-style theme option)   |
+--------------------------------------------------------------------------+
```

Third-party components that a redesign must replace or re-host:

| Component | Role | Notes |
|---|---|---|
| KodoTerm (libvterm based) | Terminal emulation widget | Needs PTY support on each OS |
| lsp-framework | LSP protocol client | Used by `LspClientImpl` |
| command-palette-widget | Ctrl+P / Ctrl+Shift+P palette | Fuzzy matching |
| image-viewer (pal) | Image view with zoom | |
| QHexView | Hex/binary editor | |
| QJsonModel | JSON tree view for previews | |
| QSimpleUpdater | Update check and installer download | See I-06 |
| WinUI3 style | Optional Windows-style theme | Mica backdrop on Windows |
| ctags (external binary) | Tag index | Downloadable on Windows |
| git (external binary) | All git features | Found on PATH |
| Formatters (external binaries) | clang-format, black, gofmt, rustfmt, etc. | Listed in `indenters.json` |

Vendored but **not built**: `lib/md4c`, `lib/cmark`, `lib/qlitehtml` (see I-11).

---

## 3. Core concepts

1. **Client and host.** Every open document or tool panel is a *client* (a tab). The tab
   host is a *server*. Clients expose a name, a state snapshot (`getState`/`setState`), a
   context menu, and their own menu and toolbar items (see item 8). The host tracks order,
   current tab, and lifecycle (`canCloseClient`, `saveClientContent`, `reloadClientContent`).
2. **Plugin.** Each feature is a plugin with a name, author, version, an
   enabled/disabled state (`canDisable`, `alwaysEnabled`, `autoEnabled`), optional config
   (`loadConfig`/`saveConfig`), and hooks for merge/unmerge into the main window.
3. **Command bus.** Plugins communicate through named commands with a string-keyed argument
   map (`GlobalCommands`, `GlobalArguments`). For each command the host asks every enabled
   plugin for a priority (`canHandleAsyncCommand`) and calls the single highest one
   (`handleCommandAsync`). The first plugin with the maximum score wins. Priorities:
   `CannotHandle=-1`, `NoPriority=0`, `Low=5`, `Medium=50`, `High=100`, `Highest=1000`.
   The handler returns a future of results. **See I-03: "broadcast" events are delivered to
   one handler only.**
4. **File-to-plugin routing.** Plugins report whether they can open a file, with a score
   (`canOpenFile`, `myExtensions`). Viewers (image, hex, file browser) use this mechanism;
   the text editor is always the editor for text files.
5. **Config.** Each plugin owns a typed config namespace. Keys are the names of config
   members (for example `TrimSpaces`, `Font`, `Theme`). Values persist in the app settings
   file. Settings are edited through a generated config dialog (`qmdiConfigDialog`), and
   each plugin is notified with `configurationHasBeenModified` when they change.
6. **Panels.** Plugins contribute dockable panels (project tree, output, issues, git, LSP
   references/debug, terminal). Panels can be hidden by default and restored from state.
   A "Hide menus" toggle (`actionHideGUI`, Ctrl+Alt+M) collapses the menu bar and toolbars
   into the minimal menu (section 4.M3). It does not hide the docked panels.
7. **Editor component behind an interface.** The document layer talks only to an editor
   interface (section 4.M5), so the editor component can be replaced without changing the
   document, the shell or the plugins.
8. **Ownership of menu and toolbar items.** Each command belongs to one owner, and the owner
   contributes it:
   - **The tab (client) owns document actions:** Save, Save As, Save without formatting,
     Close, Undo, Redo, cut, copy, paste, find and the text operations. Each tab adds these
     to the menubar and toolbar while it is current, and removes them when another tab
     becomes current. Its keyboard shortcuts work only while it is current.
   - **The shell (host) owns application actions:** New, Open, Quit, Split tabs, Settings,
     Help and the window-level items. They are always present.
   - **A plugin owns its own actions:** for example the terminal's "Toggle terminal" or the
     project manager's Build and Run. They are present while the plugin is installed.
   The menubar and toolbar are the union of these contributions, grouped and ordered by the
   host. A tab never adds to the menubar directly; it returns items to the host, which places
   them. Items that the host cannot place (for example a tab with no items) are simply absent.
9. **Tab tooltip and tab menu.** The tooltip of a tab is the full path of its file. An untitled
   tab's tooltip is its name with "(not saved yet)". A tab that is no file, such as a diff, says
   what it shows. A right click on a tab opens a menu with:
   - **Close:** the same as the tab's close button: unsaved text is asked about first;
   - **Close All** and **Close Others:** each tab that closes is asked about in turn when it has
     unsaved text. Cancel stops the rest, and the tabs that were not reached stay open;
   - **Copy File Name** and **Copy Path:** the name, and the full path, to the clipboard. Both are
     absent for an untitled tab, which has no file.
   The menu belongs to the tab widget, so the tab that was clicked is the one it acts on.
   The right click does not select the tab. A tab that waits for a file name also stops Close All.
   Status: both are done in svision4 and svision3.

---

## 4. Module reference

For each module: purpose, key code, responsibilities, public surface (commands and
settings), and redesign notes.

### M1. Application bootstrap
- **Code:** `src/main.cpp`.
- **Does:** sets app name and version; applies the native-vs-own file dialog choice from
  env var `CODEPOINTER_QT_FILE_DIALOGS`; provides fallback icons (Breeze) when the system
  has no icon theme; builds the plugin list (order matters for tie-breaks); restores
  settings from `<AppConfigLocation>/<AppName>.ini`; opens files given on the command line;
  shows the welcome screen when no tabs are restored; saves settings.
- **Plugin registration order** (ties are broken by order): TextEditor host, SplitTabs,
  Help, CodeFormat, CTags, LSP, FileSystemBrowser,
  ProjectManager, Terminal, ImageViewer, HexViewer, Git.
- **Startup defaults:** bottom, left and right panels hidden; GUI hidden until restore
  finishes; split saving disabled until restore completes.
- **Redesign notes:** keep the restore-then-open order. Keep the "no tabs → welcome" rule.

### M2. Plugin host and command bus
- **Code:** plugin manager and plugin interface in the framework (not in this repo's
  `src`); the command constants are in `src/GlobalCommands.hpp`.
- **Responsibilities:** plugin list, enable/disable, load/save of all plugin settings,
  dispatch (section 3.3), context-menu collection by `menuId` and `filePath`, open-file
  routing, best-plugin lookup for a file, and menu/toolbar assembly. Assembly means collecting
  the items that the current client and the installed plugins contribute, and placing them by
  group (section 3, item 8). Clients and plugins return items; they do not edit the menubar.
- **Redesign notes:** replace string-keyed args with typed command structs. Add an explicit
  broadcast channel (multi-subscriber) for events such as `SavedFile` and `ProjectLoaded`.
  Keep the request/response form for queries such as `VariableInfo`. Section 5 lists the
  full protocol.

### M3. Workbench shell and tab hosting
- **Code:** `src/widgets/qmdiSplitTab.{h,cpp}`, `src/widgets/SplitTabWidget.{h,cpp}`,
  `src/widgets/FilesList.*`, `src/widgets/SearchableMenuButton.*`,
  `src/widgets/bannerwidget.*`, `src/widgets/bannermessage.ui`.
- **Does:**
  - Tab host with horizontal splits (a splitter of tab widgets).
  - Tabs can be dragged between tab bars and splits. A drop indicator shows the target.
  - Middle-click on a tab closes it (`tryCloseClient`).
  - Right-click on a tab opens the client menu.
  - Double-click on empty tab-bar space opens a new file (`newFileRequested`).
  - Split count and sizes are saved (`SplitSizes`, `SplitCount`).
  - Empty split closes when its last tab closes (`closeSplitWhenEmpty`).
  - Move tab to new split; move to next/previous tab; close current tab/split.
  - Tab order and current index are part of workspace state.
  - "Split tabs" and "Move editor to new split" are in the Settings menu.
  - Banners are per-client HTML messages with optional action links and auto-dismiss.
- **Redesign notes:** split/drag/drop logic is significant, and it is easy to get wrong.
  Check drag between splits, closing the last tab in a split, and restoring split sizes
  against the parity checklist.

**Menu and toolbar contributions.** The menubar and toolbars are rebuilt when the current tab
changes, from three sources (section 3, item 8):
- the shell's own items (New, Open, Quit, Split tabs, Settings, Help);
- the current tab's items (for an editor: Save, Save As, Close, Edit, Search, Text operations,
  Format, Toggle header/implementation);
- the items of installed plugins (for example the terminal and the project manager).

Each item records its owner, so the host can remove it when that owner goes away. When no tab
is open, the document items are absent and the menubar shows only the shell and plugin items.
Keyboard shortcuts follow the same rule: a document shortcut works only while its tab is current.

**Minimal menu mode ("Hide menus"): collapsing the menu.** This is the minimal menu system and
must be reproduced. It collapses the menubar and every toolbar into one popup button, so the
window keeps the full command set without its menu bar.
- **Toggle.** The "&Hide menus" action (checkable, Ctrl+Alt+M). It is restored with the
  session. A first start, without settings, has the menus hidden.
- **What changes.** The menu bar and all toolbars are hidden (`pluginmanager.cpp:1521-1526`).
  Docked panels are not affected.
- **Replacement: an app-menu button on the tab bar.** A flat tool button sits in the top-left
  corner of the first tab bar of the first split (`qmdiSplitTab.cpp:94-171`, object name
  `fancyShmancyMenu`). It shows the app name and window icon, and opens the full menu tree as
  a popup on click (instant popup).
- **What the popup contains.** The same items as the menubar and toolbars, built when the
  popup opens: the shell and plugin items, then the current tab's items. Toolbar items appear
  in the popup as well, grouped by their toolbar. Each time the popup opens it is rebuilt, so
  the current tab's items are always up to date. A popup that was built earlier is not reused.
- **Nested, not flat.** The popup lists the menus of the menubar (File, Edit and so on), and each one
  opens its items beside it: when the pointer is over it, on a click, and with Right or Enter. Left
  and Escape go back to the list of menus.
- **Shortcut.** Alt+M opens or closes the popup. Alt+Atilde is also bound, for keyboard
  layouts where M is not the same key. The tooltip reads "Application menu Alt+M".
- **Appearance.** While the window is active, the button is filled with a light version of the
  palette highlight colour (alpha 180). When the window is not active it is transparent. Hover
  and pressed use the highlight colour. This is where the build tint is visible (section 1.1).
- **Side colour.** The popup has a coloured strip along its left side: a gradient from the highlight
  colour to a lighter one, with the app name written from the bottom to the top. The menus beside it
  have none.
- **Panel titles.** The title of every docked panel is filled with the highlight colour, and fades to a
  lighter one while the window is active. The text is bold.
- **Other tab bars** get their normal buttons; only the first bar gets the app-menu button.
- **Host behaviour in this mode.** The host is told to keep a client open
  (`keepSingleClient`, used at `qmdiserver.cpp:159` and `:220`). When the mode changes, a new
  empty document is requested if no document is open after loading
  (`qmdiSplitTab.cpp:300-310`).
- **Port requirement.** Toolbars are hidden in this mode, so every editor action is reached
  through the popup or its shortcut. Any port must keep this: one button, one shortcut, the full
  menu tree behind it (including the current tab's items), and the tint on the button. Collapsing
  and restoring must not change which tab is current, nor the tab's own state.

### M4. Document editor (`qmdiEditor`)
- **Code:** `src/widgets/qmdieditor.{h,cpp}` (about 3,100 lines, the largest module),
  `src/widgets/textoperationswidget.*`, `src/widgets/gotolineform.ui`,
  `src/widgets/searchform.ui`, `src/widgets/replaceform.ui`.
- **Does (document level):**
  - **Open / save / save-as.** Untitled buffers can be saved through Save As. The file is
    written with the chosen end-of-line style (`LineEndingSave`: Unix, Windows, or keep
    original). Trailing whitespace can be trimmed on save. A `#!` first line makes Save As
    set the user-executable bit on non-Windows systems.
  - **Format on save.** Policy is Never, Always, or In projects (`FormatBehaviour`). "Save
    without formatting" is a separate action. Formatting runs before the write and blocks
    the save with a local event loop.
  - **Autosave / backup.** Modifications start a 5-second single-shot timer. The backup
    lives in `~/.<app name>/backups/` (section 6.0). The uid is random per editor and stored in
    the session state. On the next start the backup is loaded if the state has a uid.
    Backups are deleted on a clean save or on closing an unmodified buffer.
  - **External change detection.** A file watcher tracks the open file. After a change the
    handler waits 200 ms (debounce), then:
    - if the buffer is unmodified, the file is reloaded silently;
    - if the buffer has unsaved changes and the editor has focus, a modal Yes/No prompt asks
      whether to reload; if the editor is not focused, the same choice is shown as a banner;
    - if the file was deleted, a banner says so and offers Dismiss.
    The buffer is read-only while the prompt is open. With the `AutoReload` setting on (the
    default), an unmodified buffer reloads silently; with it off, an unmodified buffer asks
    first, like a modified one.
  - **Preview toggle** for Markdown, SVG, XPM, JSON, XML, and Qt UI forms. `AutoPreview`
    controls whether it opens by default. The Preview button, Ctrl+. and Edit → Toggle preview
    show or hide the preview side of the editor.
  - **Editor and preview split.** The text editor and the preview are the two children of one
    horizontal splitter (`qmdieditor.cpp:371-385`, added to the layout at `:496`). The only
    command that hides a side is the preview toggle, which hides the preview. Nothing hides the
    text side, the splitter does not set child collapsing, and split positions are not saved
    (I-29). A new port should provide both hide commands and keep the split position.
  - **Preview rendering is skipped while the preview is not visible.** It is hidden when its
    button is off, when the editor is not shown, or when the splitter has collapsed it to zero
    width. Edits made meanwhile are rendered when the preview is shown again (on tab selection
    or when the splitter moves). Implemented in `qmdieditor.cpp` (`updatePreview`,
    `handleTabSelected`, splitter `splitterMoved`).
  - **A slow preview waits for a pause in typing.** A preview that takes longer than about 30 ms
    to make does not follow each key: it is made again 400 ms after the last edit, so typing stays
    quick in a large file. The JSON tree must not measure every row at each layout, and keeps
    the branches the user opened or shut, and the selection, when the text changes.
  - **Session state.** Cursor, selection anchor/position, scroll, zoom, read-only flag,
    base directory, and uid are saved. Restore reapplies them.
  - **Context menu.** Copy file name, copy full path, and the code-action submenu.
- **Does (editing):** the items below are owned by the editor tab and appear while it is
  current (section 3, item 8).
  - Edit menu: undo, redo, copy, cut, paste.
  - Text operations submenu: delete line, cut line, copy line, paste line, join lines,
    duplicate selection, move line up and down, toggle comment, change case (upper, lower,
    capitalize), reformat code, toggle header/implementation.
  - Search menu: find, find next, find previous, replace, go to line.
  - The find field searches as you type (incremental find). The search runs from the current
    position (`textoperationswidget.cpp:93-122`; `issueSearch` with its incremental flag at
    `:422-429`).
  - Find/replace/goto appear as an inline bar with a search history (`SeachHistory`).
  - Bookmarks: toggle, next, previous.
  - Folding: fold, unfold, fold top-level, unfold all, toggle fold.
  - Find matching bracket.
  - Indentation menu: None, Normal (previous line), C-style, Lisp, Scheme, XML, Python,
    Ruby, Markdown. The enum has these algorithms (`IndentAlgorithm`).
  - Highlighter chooser (per language), theme chooser (in the editor host's Settings menu).
- **Does (language intelligence):**
  - Diagnostics per line, grouped by owner, with severities Error, Warning, Information,
    and Hint. Owners clear independently.
  - Gutter marks and line messages.
  - Completion popup (CompletionCallback with prefix, previous word, and separator).
    Exclusive mode blocks other sources.
  - Call tips / signature help while typing inside a call.
  - Hover tooltips for variable info and keyword info.
  - Code-action margin marker per line, and a "Fix available..." menu.
  - Inline rename (new name typed at the symbol), plus the Rename dialog.
  - Follow symbol (a menu when there are several definitions).
  - Find all references (menu, or a panel via "Show all results in a panel").
- **Redesign notes:** this is the component most worth redesigning. Split the document
  logic (I/O, save policy, backup, watch, session state) from the presentation. The
  current file mixes both, and its FIXME says so (I-18). The editor interface in M5 is a
  good seam to reuse.

### M5. Editor component interface
- **Code:** `src/widgets/codeeditorinterface.h`, `src/widgets/codeeditorfactory.h`,
  `src/widgets/textoperationsadapter.h`, `src/widgets/qttextoperationsadapter.*`.
- **What it is:** the seam between the document layer and the editor component. It lists
  every operation the document layer calls. It is the API surface, not the feature list:
  the features an editor must provide are in 4.M7.
- **Contract:**
  - Document: text, characters, set/clear/modified/read-only, undo/redo and availability
    callbacks, copy/cut/paste, replace text, apply LSP-style text edits with a
    "expected old name" guard, find text, remove modifications.
  - Cursor: line and column (0-based), selection, goto, word range at position, caret
    rectangle, cursor state save/restore.
  - Completion, call tip, code action, diagnostics, line marks (bookmark, warning, error,
    info, breakpoint, executing), highlighter by id, indent algorithm, wrap mode, font,
    theme file and theme list, visual toggles (whitespace, indentation guides, bracket
    matching, soft wrap, line numbers, smart home/end, solid edge at a column, mark
    area, folding area, minimap, mark current word, frame).
  - Actions (`CodeEditor::Action`): delete, cut, copy, paste line; join; duplicate; move;
    toggle comment; indent/unindent; completion; insert above/below; bookmarks; folds;
    matching bracket.
- **Language metadata:** the editor reports languages (`id`, names, indent algorithm) and
  file extensions, so the highlighter and indenter can be chosen per file.
- **Redesign notes:** the interface is a good starting list of editor operations. The port may
  rename or split it. The current design also has a per-file "score" to pick between several
  editors; with one editor that is not needed, and the port should not carry it over.

### M6. Text editor host plugin
- **Code:** `src/plugins/texteditor/texteditor_plg.{h,cpp}`.
- **Does:**
  - Creates text editors for text files.
  - Themes: theme chooser, theme files in `~/.<app name>/themes/`.
  - File dialog filters (C/C++ sources, headers, other sources, text, projects, text
    images, all files). `myExtensions` lists them.
  - New file (Ctrl+N) creates an untitled editor.
  - Settings (config keys): `ShowToolbar`, `TrimSpaces`, `SmartHome`, `WrapLines`,
    `AutoReload`, `ShowWhite`, `ShowIndentations`, `HighlightBrackets`, `MarkCurrentWord`,
    `Margin`, `MarginOffset`, `ShowLine`, `SoftWrapping`, `LineEndingSave`, `Font`,
    `Theme`, `AutoPreview`, `SeachHistory`, `FormatBehaviour`.
- **Redesign notes:** the "This file is handled better by X" banner and the reopen action
  exist only to choose between several editors. With one editor they are not needed.

### M7. Editor requirements

The editor is one component. This section lists what it must do. It does not say how; the
implementation is free to use any component that meets the list. The API it is driven
through is in 4.M5.

Each feature has a tag:
- **Alpha**: needed in the first alpha.
- **Parity**: needed to reach full parity; may come after the alpha.
- **Optional**: not required in any release. Line numbers are optional everywhere.

Sections 7.3 to 7.6 are the parity checklist for these features.

#### M7.1 Files and documents
- Open a text file, save, save as, new untitled document. Untitled documents ask for a name
  on save. **Alpha**
- UTF-8 text. Other encodings are not supported today (I-24). **Alpha**
- End-of-line style on save: Unix, Windows, or keep the original. **Alpha**
- Modified marker in the title, and an executable marker for scripts. **Alpha**
- Read-only mode, set by the user and locked while a reload prompt is open. **Alpha**
- External change handling: silent reload of unmodified buffers, Yes/No prompt for modified
  buffers, banner for deleted files (section 4.M4). **Alpha**
- Autosave backup while editing, restored on the next start, removed on a clean save. **Alpha**
- Trim trailing spaces on save (setting). **Parity**
- Format on save: never, always, or in projects (setting). Depends on the formatter.
  **Parity**
- Save without formatting. **Parity**
- Executable bit set for scripts on Save As, outside Windows. **Parity**

#### M7.2 Editing
- Typing, selection, undo, redo, cut, copy, paste. **Alpha**
- Go to line. **Alpha**
- Word wrap at the widget width, and a soft-wrap setting. **Alpha**
- Smart Home and End (setting). **Parity**
- Duplicate line or selection, delete line, cut line, copy line, paste line, join lines, move
  line up and down, insert line above and below. **Parity**
- Toggle comment for the language. **Parity**
- Indent and outdent. **Parity**
- Change case of the selection: upper, lower, capitalise. **Parity**
- Indentation rules per language: none, normal (previous line), C-style, Lisp, Scheme, XML,
  Python, Ruby, Markdown. **Parity**
- Apply a set of text edits from outside the editor, checked against the expected old text.
  Used by rename and code actions. **Parity**
- Reformat the whole document with the formatter, from the menu. **Parity**
- Toggle between a source file and its header (F4). **Parity**

#### M7.3 Search and navigation
- Find, find next, find previous, with the search text kept. **Alpha**
- Replace. **Alpha**
- Incremental find, which moves as you type. **Parity**
- Search history shared by all editors (setting). **Parity**

#### M7.3a Find form (as built)
The find form is part of the plain text editor (section 4.M5). It sits at the bottom of the
editor's tab, under the text, and stays hidden until a command opens it. The form is a set of
labelled rows, one row per task. The search logic is plain code (`src/editor/find.cpp`), so it can
be tested without a window. The text fills the tab to its edges, with no padding around it.

- **Commands (Edit menu, owned by the tab):** Find (Ctrl+F), Find Next (F3), Find Previous
  (Shift+F3), Replace (Ctrl+H), Go to Line (Ctrl+G).
- **Toggling:** a command opens its form. Running the same command again hides the form. Running a
  different command switches the form to its own rows.
- **Find row:** "Find:" field, Previous, Next, a status message and Close. Find opens this row. A
  selection on one line fills the field, and focus moves to the field.
- **Replace row:** "Replace with:" field, Replace and Replace All. Replace opens this row with
  the Find row above it. The row is hidden for read-only text.
- **Go to Line row:** "Go to line:" field, Go and Close, with its own status message. The field
  starts with the current line. Go moves the cursor to the start of that line and scrolls it into
  view. A line number outside the text, or text that is not a number, gives a message and does not
  move the cursor.
- **Keys:** Enter in the find field finds the next match. Enter in the replace field replaces the
  current match. Enter in the line field goes to the line. Escape closes the form while focus is
  inside it. Closing returns focus to the text.
- **Searching:** starts at the end of the selection going forward, and at its start going back.
  It wraps around the text. The search is case-sensitive. An empty field finds nothing. When there
  is no match, the status says "Not found".
- **Incremental find:** the text is searched on every change of the find field, and the match is
  selected and scrolled into view while focus stays in the field. Each change searches again from
  where the search began, not from the match shown: a longer text can stay on the same match, and
  deleting a letter goes back. The search begins at the selection, or at the cursor. If the user
  moves it, or Find Next does, the search begins there. With no match, or an empty field, the cursor
  returns to where the search began. Status: done in svision4 and svision3.
- **Replacing:** Replace changes the current selection only when it is exactly the match. Otherwise
  it first goes to the next match. Replace All changes the matches from the last to the first, so
  each one is a separate undo step. The status says how many were replaced.
- **Still open (Parity):** case and whole-word options, and search history shared between editors.

### What the alpha editor must do, in short
A plain editor is enough for the alpha: open, edit, undo and redo, copy and paste, find,
replace, go to line, word wrap, cursor and scroll memory, font, read-only, external change
handling, the autosave backup, and the file actions in M7.1. Everything tagged **Parity** can
wait.

A plain editor carries the port up to and including Stage G. From then on it is not enough: the
language tools need the code editor of Stage H (section 11).

### Redesign notes
- Keep the external-change prompt and the autosave backup in the alpha, since both protect the
  user's text.
- Highlighting, folding, completion and call tips are the features most dependent on the choice
  of editor component. Decide them with the editor, at the start of Stage H, not in advance.

### M8. Viewers and previews
- **Code:** `src/widgets/textpreview.*`, `src/widgets/xmltreemodel.*`,
  `src/plugins/imageviewer/*`, `src/plugins/hexviewer/*`.
- **Preview modes** (used inside the editor): Markdown (rendered), SVG (rendered), XPM
  (image), JSON (tree), XML (tree), Qt UI form (rendered, with an "open in designer"
  button). TOML and YAML are commented out in the old app.
- **TOML and INI preview.** A TOML file has a tree preview like that of JSON, with the rows in the
  order of the file. An INI file is read as TOML. One that is not valid TOML, for example because
  a text has no quotes, shows one row with the error and its line. Status: done in svision4 and
  svision3.
- **Image viewer:** opens image files. Zoom in, zoom out, fit, original size. Context
  menu: copy file name, copy full path.
- **Hex viewer:** opens binary files. Find, replace, copy as binary, copy as hex, paste as
  binary, paste as hex. Context menu: copy file name, copy full path.
- **Redesign notes:** Markdown is rendered with a basic built-in renderer. The release
  notes for 0.2.0 mention a planned upgrade (see I-11).

### M9. Project model, build and run
- **Code:** `src/plugins/ProjectManager/ProjectManagerPlg.{h,cpp}` (about 2,000 lines),
  `ProjectBuildConfig.*`, `kitdetector.*`, `kitdefinitions.*`, `kitdefinitionmodel.*`,
  `CompilerOutputDecoders.*`, `ProjectIssuesWidget.*`, `ProjectSearch.*` and their `.ui`
  files.
- **Project detection.** A project is recognised by a directory or file:
  - `CMakeLists.txt` (CMake)
  - `Cargo.toml` (Cargo)
  - `go.mod` (Go)
  - `meson.build` (Meson)
  - `codepointer.json` (custom)
  The project file in the repo root is committed as project configuration.
- **Project list.** Open directories persist (`OpenDirs`). Actions: open a directory as a
  project, add an existing project, close a project, clear a project (delete build
  directory), and a project combo to switch projects. A project-file watcher reloads on
  change (`ProjectConfigChanged`).
- **Project description and tasks.** The `codepointer.json` file, its fields, variables,
  and how tasks and executables are detected and run are in section 6.2.
- **Tasks and executables.** Run button runs the active executable (Ctrl+R). Run-task runs
  the active task (Ctrl+B). Successful build tasks trigger `BuildFinished`. Menus list all
  tasks and executables, and a "Run script" action is added for script files. Save-before-task
  is optional (`SaveBeforeTask`).
- **Run pipeline.** Runs in a PTY (`releaseTaskPty`, `stopRunningTask`). Output goes to a
  console panel (`BlackConsole`, `ConsoleFont`). Environment is extended by `ExtraPath`.
- **Issues.** Compiler output is decoded into file, line and severity by these detectors:
  GCC/Clang, MSVC `cl`, Cargo, Go, and a generic one. A panel lists issues with toggles for
  warnings, errors, and others, sorted by column. Clicking an issue scrolls the output
  (`ScrollOutput`). Issues decorate open editors (as diagnostics).
- **Kits.** Toolchain scripts, described in section 4.M9.1.
- **Project search.** Inputs: search path, pattern, include glob, exclude glob. Toggles:
  whole words, case sensitive, regex, collapse file names. Results are grouped by file with
  line numbers. The search starts on the Search button, which then reads "click to stop".
  The search is not incremental. The regex field is checked as you type
  (`ProjectSearch.cpp:257-318`).
- **Project file tree filter.** Each project's `displayFilter` and `hideFilter` limit the
  file tree (not the build output). Both are comma-separated globs (section 6.2.2a), expanded
  with the project variables before use (section 6.2). Two global settings, `FilterShow` and `FilterOut`, exist in the settings
  dialog; how they combine with the per-project filters was not traced.
- **Redesign notes:** the issue decoders are pure logic, so they are easy to port as a
  headless module. Project search runs on a worker thread (`ProjectSearch.cpp:412`).

#### M9.1 Kits

A kit is a generated script that sets up a toolchain environment and runs a task inside it.
Projects run their tasks and executables through the selected kit (section 6.2.3).

- **Files.** Kits are script files named `qtedit-kit-N.sh` (or `.bat`) in
  `~/.<app name>/kits/`. Each starts with header lines that give the display name and author:
  `# @@ name = ...` and `# @@ author = ...` for shell and PowerShell, `rem @@ ...` for batch
  (`kitdetector.cpp:57-58`, `:89-90`).
- **Discovery.** `findKitDefinitions` scans the folder for `.sh`, `.bat` and `.ps1` files whose
  first lines carry the `@@` header. A file with the header is a kit, whoever wrote it.
- **Generation.** `generateKitFiles` (`kitdetector.cpp:684-770`) writes a "System" kit, Rust
  kits, and compiler kits. A compiler kit pairs a compiler with a Qt install, where an unknown
  Qt is a wildcard. Generation runs only when the user chooses "Recreate kits". Startup only
  scans the folder (`ProjectManagerPlg.cpp:737`).
- **Recreate deletes first.** Before it writes new kits, recreate deletes every regular file in
  the folder whose name starts with `qtedit-kit-` (`kitdetector.cpp:798-804`). This includes
  kits the user wrote with that name (I-30).
- **Selection.** The kit picker sets the current kit. When one is set, the kit script runs
  instead of the command, with `source_directory`, `build_directory`, `run_directory` and
  `task` in its environment (section 6.2.3). With no kit, the command runs directly.
- **Editing.** "Edit this kit" opens the kit file in the editor (`ProjectManagerPlg.cpp:689-695`).
  There is no kit editing UI and no form for kit fields.
- **Other plugins.** Plugins have no kit API. They can read the current kit through
  `getCurrentKit`, and the designer command receives it as `CurrentKit`.
- **Actions.** Rescan kits, recreate kits, open the kits folder, edit the current kit, and open
  the designer from the selected kit (`RunDesigner`, `ProjectManagerPlg.cpp:1014-1018`).
- **Redesign notes:** keep the kit file format, so existing kit files keep working. Recreate
  should delete only files the generator itself wrote, and the port should say which files it
  owns. The toolchains detected are MSVC, MinGW, GCC, Clang, Rust, Blood, and UI-designer installs.
- **Blood kit.** Blood is looked for in PATH and in the folder of its installer (`~/.blood/bin`, on
  Windows `%LOCALAPPDATA%\Programs\Blood\bin`). Its kit puts that folder first in PATH. When the IDE
  itself runs with `BLOOD_CC`, the kit keeps that value too. When a Blood project is built or run
  without a kit, and `blood` is not in PATH but is installed, the IDE offers to make the kits and to
  use this one.
- **Which files the generator owns (Blood port).** A generated kit has a third header line,
  `@@ generated = HASH`, a hash of the rest of the file. Recreate deletes a file only when that hash
  still fits, so a kit that the user wrote or changed stays. The chosen kit is found again by name.

### M10. Language server integration (LSP)
- **Code:** `src/plugins/LSP/*`. Key files: `LspPlugin.cpp` (about 1,800 lines),
  `LspClientImpl.{hpp,cpp}`, `lsp_synced_content.h`, `lsp_diagnostic.*`,
  `lsp_text_edit*`, `LspReferencesWidget.*`, `LspDebugWidget.*`, `lsp-servers.json`.
- **Bundled server definitions** (`lsp-servers.json`):
  - clangd (C, C++, ObjC)
  - gopls (Go)
  - pylsp (Python)
  - rust-analyzer (Rust)
  - sourcekit-lsp (Swift)
  - typescript-language-server (JS, TS)
  - bash-language-server (sh, bash)
  - yaml-language-server (YAML)
  - json-language-server (JSON)
  Each definition has `name`, `homepage`, `binary`, `arguments` (with variables such as
  `${build_directory}`) and `suffixes` (extension to language id).
- **Server lifecycle.** One server per (project root, server id). Started when a matching
  file is opened or a project loads. Restartable from the debug panel. All servers stop on
  shutdown. Progress is reported per root. Missing binaries produce a message. Definitions
  can be downloaded if the user file is missing (`downloadServersDefinitions`).
- **Document sync.** Opened documents are tracked with version numbers. Dirty documents are
  flushed in batches. Open documents are reconciled against the editor set. Changes are
  observed through a file watcher on the definitions file.
- **Requests and features:**
  - completion (with a completion mode per editor)
  - hover (variable info, keyword info)
  - signature help
  - definition (follow symbol)
  - references (menu or panel)
  - code actions (quick fixes and refactorings, including ones that need an execute command)
  - rename (inline and cross-file, with server error reporting)
  - diagnostics (publish, stale-marking)
  - document symbols (ListSymbols)
- **Cross-file edits.** Rename and code actions apply edits across files (`applyTextEdits`
  with an expected-name guard).
- **Debug panel:** trace messages, per-server status (ready, running, document count,
  root), capabilities, open documents, recent stderr, restart.
- **Redesign notes:** the JSON-RPC client is independent of the UI and should be ported as
  a headless service. Positions are `int` in the client. The protocol's unsigned type is produced only at the
  request boundary.

### M11. Symbol index: ctags
- **CTags** (`src/plugins/CTags/*`):
  - Loads a tags file per project. Scans files or directories through the external ctags
    binary (`CTagsBinary`, default `ctags`).
  - Handles `VariableInfo` and `KeywordTooltip` at Medium priority. Also handles
    `ProjectLoaded`, `ProjectRemoved` and `BuildFinished` (see I-03).
  - On Windows, can download ctags (`DownloadCTags`, `CTagsHomepage`).
  - Tag fields: class, struct, function, method, variable, enum name and value, namespace,
    macro, type, prototype, file scope, inheritance, language, kind, regex.
- **Redesign notes:** ctags is the only symbol index in the shipped app, so it is the only
  one to reproduce. `ListSymbols` has no handler in the shipped app (section 5).

### M12. Formatter
- **Code:** `src/plugins/CodeFormat/*`, data in `indenters.json`.
- **Does:** runs an external formatter on a file. The built-in registry comes from
  `indenters.json`. A user registry is loaded from `~/.<app name>/`, and a file watcher
  reloads it. Extra search paths (`ExtraPaths`) and ignored files (`IgnoredFiles`) are
  settings. Formatting runs on a thread pool.
- **Built-in formatters (14):** Markdown (rumdl), C/C++ (clang-format), JS/TS/HTML
  (prettier), Python (black), Go (gofmt), Rust (rustfmt), C# (dotnet-format), Shell
  (shfmt), Lua (stylua), YAML (yamlfmt), SQL (sql-formatter), PHP (php-cs-fixer),
  Terraform (`terraform fmt`), TOML (taplo).
- **Formatter definition fields:** `name`, `exts`, `binary`, `stdin`, `stdout`,
  `requires_filepath`, `args` (with `$filepath`), `download` (homepage and install commands
  per platform).
- **Redesign notes:** formatter discovery, invocation and error reporting are headless.
  Port the table with the file.

### M13. Git
- **Code:** `src/plugins/git/*`: `GitPlugin.cpp` (about 640 lines), `CommitForm.*`,
  `CommitModel.*`, `CommitDelegate.*`, `CreateGitBranch.*`, and `.ui` files.
- **Does:**
  - **Log.** Log for the current file and log for the project or directory. Commit list with
    a graph column, author, date, and subject. Commit details show the full message and a
    per-file diff.
  - **Diff.** Diff of the current file.
  - **Revert.** Revert the current file.
  - **Commit dialog.** Status table of changed files (modified, added, deleted, renamed,
    copied, untracked). Diff preview for the selected file. Commit message editor.
    Revert selection. Commit. Push. Amend.
  - **Branches.** Refresh, create (dialog), delete, checkout.
  - **Stash.** A "git stash" menu item exists but has no handler (I-05).
  - Completion for nameless files (a release note).
- **Redesign notes:** all git operations call the git binary (`GitBinary`, default `git`,
  found on PATH). The parser for log, status and diff is pure logic and should be ported
  as a headless module.

### M14. Terminal
- **Code:** `src/plugins/Terminal/*`.
- **Does:** a terminal widget in a dock, toggled from the File menu ("Toggle terminal"). It
  is built on KodoTerm (libvterm). Settings: `TerminalFont`, `ThemeFile`, `ThemeFileChoose`,
  `PromptPreview`, `TrippleClickClick` (select a line), `CopyOnSelect`,
  `PasteOnMiddleClick`, `AudioBell`, `VisualBell`, `AntiAlias`, `InitialDir`. A preview
  shows the prompt. Theme files are chosen from a file dialog.
- **Redesign notes:** the emulator needs PTY support on Linux, macOS, FreeBSD and Windows
  (ConPTY). A TODO in the plugin (`TerminalPlugin.cpp:239`) asks for a normal widget to edit theme files.

### M15. Help, updates, welcome, and command palette
- **Code:** `src/plugins/help/help_plg.{h,cpp}` (about 860 lines) and the palette from the
  command-palette library.
- **About dialog.** The top is a banner with the app name, a gradient whose hue moves around the
  highlight colour, and three waves. The parts run for 5 to 19 seconds, then everything runs
  backwards, and so on. It moves only while the dialog is open.
  The dialog also names the toolkit, so a port needs no second About item for it.
- **Help menu:** Check for updates, About, Visit homepage, Install desktop file (Linux),
  Search action in UI, Show welcome screen, About the toolkit, and a debug update check
  (only in debug builds with `DEBUG_UPDATES`).
- **Update checks.** Schedule (`UpdatesChecks`): never, every time, daily, weekly. Channel
  (`UpdatesChannel`): stable or testing. The last check time is stored as a string. The
  manifest URL is hard-coded to the project's `updates.json` on GitHub raw. The repo copy
  lists per-platform entries (`open-url`, `latest-version`, `download-url`, `changelog`,
  `mandatory`). Updates can be disabled at build time (`CODEPOINTER_DISABLE_UPDATES`, used
  by Flatpak).
- **Welcome screen** shows when no tabs are restored.
- **UI style option** (`UseWinUI3Theme`): applies a Windows-style theme with a Mica backdrop
  on Windows.
- **Command palette:**
  - Ctrl+P: quick open file (fuzzy, over project files).
  - Ctrl+Shift+P: commands (fuzzy, over menu actions).
- **Redesign notes:** the updater is the most security-sensitive module (I-06).

### M16. Terminal-independent extras
- **File system browser** (`FileSystemBrowserPlugin`, in the framework layer): a tree of
  the project folders, used for navigation and project file filtering.
- **Split tabs plugin** (`src/plugins/SplitTabsPlugin/*`): the two Settings-menu actions
  and the split persistence (M3).
- **Shared editor history** (`SharedHistoryModel`): search history shared across editors.

---

## 5. Command protocol (reference)

Commands are named constants in `src/GlobalCommands.hpp`. Arguments are keys in
`GlobalArguments`. Each row names the handler in this snapshot.

| Command | Kind | Main arguments | Handled by (current) |
|---|---|---|---|
| `OpenFile` | request | FileName | host |
| `LoadedFile` | event | FileName | editors, plugins |
| `SavedFile` | event | FileName, Client | plugins (LSP, git) |
| `ClosedFile` | event | FileName | plugins |
| `DisplayText` | request | Content, ReadOnly, Name | editor host |
| `BuildFinished` | event | ExitCode, TaskName | CTags (Medium) |
| `ProjectLoaded` | event | ProjectName, SourceDirectory, BuildDirectory | **LSP (High)**; CTags (Medium) — see I-03 |
| `ProjectRemoved` | event | ProjectName | **LSP (High)**; CTags (Medium) — see I-03 |
| `ProjectConfigChanged` | event | ProjectName | LSP (High) |
| `ScrollOutput` | request | LineNumber | project output panel |
| `VariableInfo` | query | FileName, LineNumber, ColumnNumber, Tooltip | LSP (Highest); CTags (Medium) |
| `KeywordTooltip` | query | FileName, LineNumber, ColumnNumber | LSP (Highest); CTags (Medium) |
| `SignatureHelp` | query | Position, Tooltip | LSP |
| `RenameSymbol` | request | FileName, LineNumber, ColumnNumber, NewName, ErrorMessage | LSP |
| `FindReferences` | query | FileName, Position | LSP |
| `ShowReferences` | request | list of locations | LSP (references panel) |
| `CodeAction` | query | range, OnlyCodeActionKinds, Actions | LSP |
| `ApplyCodeAction` | request | Name, Type, Tags (edits) | LSP |
| `ReformatCode` | request | FileName, Content | CodeFormat |
| `FindMatchingFile` | query | FileName | ProjectManager, LSP |
| `GetProjectForFile` | query | FileName → ProjectName, SourceDirectory | ProjectManager |
| `ListSymbols` | query | FileName, PreviousWord, Separator | none in the shipped app |
| `RunQtDesigner` (designer) | request | CurrentKit, FileName | ProjectManager |

Priorities used above: LSP `Highest` (1000) for file queries when a server is running; LSP
`High` (100) for project events; CTags, CodeFormat `Medium` (50).

Result keys: `Actions` (code-action entries with `Name`, `Type`, `Tags`), `ErrorMessage`,
`Tooltip`, `ExitCode`.

---

### 6.0 Private app data folder

All app data lives in one private folder: **`~/.<app name>/`**, where `<app name>` is the app name of
the build (section 1.1): `~/.codepointer-dev/` for the default `DEV` build. It is in the home
directory and its name starts with a dot, so it is hidden. The app creates it on first use. Nothing else is
written to it. The reproduction must not use the toolkit's or the platform's config and data
locations for app data.

Its contents:

- `settings.ini`: **all** settings and session state, in one file, with a section per plugin. The
  global plugin's section (`[global]`) holds the session: window size, maximized state, the open
  documents in tab order, the current tab and the projects (section 6.1). Written on exit, when a
  setting changes, and when the project, task, program or kit changes. Never on a timer. Read on
  start.
- `backups/`: autosave backups. `autosave-<hash>.txt` for a saved file, and
  `autosave-untitled-N.txt` for an untitled document. An untitled document always has a backup,
  even when it is empty, so a new document comes back after a restart. A saved file has one only
  while it has unsaved changes. Every few seconds the backup of the current document is written, only
  if its text changed; a document that was just left gets its last changes written once. On exit
  every changed document is written. Backups are read on start (section 4.M4).

On quit, unsaved text is written to its backup and nothing is asked. On start, a newer backup is
restored without asking, and each untitled backup reopens as an untitled tab. A tab that is closed
by its own close button still asks about unsaved changes.

| Item | Location | Written by | Read by | Notes |
|---|---|---|---|---|
| Settings and session | `~/.<app name>/settings.ini` | each plugin's section; the global plugin's `[global]` section, on exit | `restoreSettings`, on start | Per-plugin keys (section 4); session state in `[global]` (section 6.1) |
| Autosave backups | `~/.<app name>/backups/` | editor autosave, on exit | editor load, on start | Deleted on a clean save or when an unmodified tab closes |
| Kit definitions | `~/.<app name>/...` | kit detector | ProjectManager | Rescan/recreate actions |
| ctags data | `~/.<app name>/...` | CTags download | CTags | Windows download |
| Project file | `codepointer.json` in project root | user | ProjectManager | Committed to git |
| Per-developer config | `codepointer-config.toml` | **not implemented** | — | See I-10 |
| LSP definitions | `~/.<app name>/lsp-servers.json` (user); bundled copy in build | download or user | LSP | Extra binary paths |
| Formatter definitions | bundled `indenters.json`; user copy in `~/.<app name>/` | user | CodeFormat | Watched for changes |
| Update manifest | remote `updates.json` | release process | Help | Hard-coded URL |

---

## 6.1 Configuration system

### The global plugin and the single settings file
Every setting and every piece of session state lives in `~/.<app name>/settings.ini`. There is no
other settings or session file. The file has one section per plugin, named by the plugin's id:
`[editor]`, `[updates]` and so on.

The file is valid TOML, so the preview of the app can show it. Text is written in double quotes,
numbers and `true` or `false` without. Text without quotes, as older versions wrote it, is still
read.

**The global plugin** is a built-in plugin with the id `global`. It is always installed and cannot
be disabled. It owns the shell's state, which is not any one plugin's:
- `width`, `height` (integers), `maximized` (`true` or `false`): the window size and state.
  The window position is not saved (Wayland does not allow it);
- `current` (integer): the index of the tab that was shown;
- `document.N` (text): the open documents, numbered from 0 in tab order. A file is its path. An
  untitled document is `untitled:N`. A number that is missing ends the list;
- `project.N.root` (text), `project.N.show` and `project.N.hide` (text, optional): the projects in
  the order they were added. `show` and `hide` are the values typed in the Project panel; when
  one is absent, the project's `codepointer.json` value applies (section 6.2.2a);
- `current_project` (integer): the index of the active project at start (0 when there is none);
- `theme` (`dark` or `light`) and `hide_menus` (`true` or `false`): only in the Blood port so far.

The global plugin's items are declared like any other plugin's (section 11, Stage 0). The shell
writes them on exit and when they change, and restores them on start before the window shows. A
missing or badly typed value takes its default, as for any setting. Entries that a list needs
(documents, projects) are read in numeric order until one is missing.

The file is read in full before any plugin declares its items. A key that nothing declares is
kept as text and written back on save, so a setting of a plugin that is not installed, or of a
newer version, is not lost. A plugin that declares a key later takes the value from that text.

Backups are not settings and stay in `backups/` (section 6.0): they hold document text, which
does not belong in an INI file.

### What it is today
Plugin settings are not written by hand. The bundled plugin framework (in `lib/qmdilib`,
not part of this repo's `src`) provides a schema, a value store, persistence, and a generated
settings dialog. Plugins only declare their items; the framework does the rest. This is the
part to re-create in the port, but the design is not locked in (see the last subsection).

### Parts
1. **Item schema** (`qmdiConfigItem`, built with `qmdiConfigItem::Builder`). Each item has:
   - `key`: stable id, used as the name in the settings file (`TrimSpaces`, `Font`, ...).
   - `displayName`, `description`: shown in the settings dialog.
   - `type`: one of String, Bool, Int8/16/32, UInt8/16/32, Float, Double, StringList,
     OneOf, Font, Path, PathList, FileList, Button, Label, Json, Custom.
   - `defaultValue`, plus `possibleValue` for OneOf choices.
   - `userEditable`, `forceShow`, `saveValue` (false means the value is never written).
   - The app uses 9 of these types: Bool (26 items), String (13), StringList (3), Path (3),
     PathList (2), Font (4), OneOf (4), Label (4, read-only text, can hold a link), Button (2,
     runs a callback with the dialog and the key; the CTags download uses it).
2. **Plugin config** (`qmdiPluginConfig`). Holds `pluginName` (the settings group name and
   the dialog list entry), a `description`, and the item list. Values are read and written by
   key (`getVariable<T>`, `setVariable`), and an item can be looked up with `getConfigItem`.
3. **Typed binding in the plugin.** A plugin declares a `Config` struct with
   `CONFIG_DEFINE(TrimSpaces, bool)`. The macro generates a key constant (`TrimSpacesKey`),
   `getTrimSpaces()` and `setTrimSpaces()`. The rest of the plugin calls these typed accessors,
   not the string keys. Example: `texteditor_plg.h` (Config struct) and
   `texteditor_plg.cpp:41-60` (item definitions).
4. **Global config** (`qmdiGlobalConfig`). The set of plugin configs, keyed by plugin name.
   It can set defaults, load defaults from a JSON definition file, and load or save all values
   to JSON. The app does not call the JSON path; it persists through the INI path (below).
5. **Persistence.** `IPlugin::loadConfig` and `saveConfig` write each plugin's items into its
   own group of the app settings file (`<AppConfigLocation>/<App>.ini`). A key missing from the
   file takes its default. Items with `saveValue=false` are skipped. Restore runs before files
   are opened; save runs on exit.
6. **Settings dialog** (`qmdiConfigDialog`, opened from Settings → Config, `actionConfigure`).
   A plugin list on the left, the widgets for the selected plugin on the right, and OK, Cancel
   and Reset to defaults. Each item type has a widget factory: create the widget, read its value,
   set its value, and parse or serialise the value as JSON. A custom type registers its own
   factory (`qmdiTypedConfigWidgetFactory`). Button and Label items get a callback and a link
   handler.
7. **Change notification.** After OK, each affected plugin gets
   `configurationHasBeenModified()`. Examples: the editor re-applies theme and font, the help
   plugin re-applies the UI style, the terminal reloads its theme.

### Behaviours the port must keep
- Every item in section 4 keeps its key name, default, and display text, so that settings
  files from the current version still read correctly (or a one-time migration is provided).
- A missing key uses the default, and unknown keys are ignored.
- Values are saved per plugin group, and restored before the first document opens.
- Reset to defaults works per plugin.
- A plugin's own defaults can depend on the platform (for example, the LSP extra-paths default
  is computed at startup).
- The settings window lists every plugin with settings, and changes take effect after OK.

### This is not locked in
The configuration system above is what the current framework does. It is not a requirement of
the port. The port needs these things, and it may build them however it likes:

- a schema per plugin: key, type, default, display name, description, and constraints
  (choices, numeric range, file or folder);
- a store with get and set by key, and a change notification;
- persistence into per-plugin sections, with defaults for missing keys;
- a settings UI generated from the schema, with a widget per type and a way to add buttons and
  labels with actions;
- a way for a plugin to be notified when its values change.

Options a port could use, not a recommendation:
- Typed structs per plugin, filled from a schema table. This removes the string-key mistakes and
  is a good fit for a statically typed language.
- A JSON or TOML file per user for settings, with the same schema driving the UI.
- A generated settings UI from the schema, with the type list reduced to the types the app uses.

Two separate file concerns, which the port should keep apart:
- settings (per user, all plugins): the INI file today;
- project configuration: `codepointer.json`, committed to git, owned by the project manager; and
  the planned per-developer `codepointer-config.toml`, which is not implemented (I-10).

---

## 6.2 Project description, tasks and executables

A project describes a source tree, how to build it, and what to run. It is either a file
the user writes (`codepointer.json`) or a description the app detects from the source tree.
Both produce the same internal model (`ProjectBuildConfig`), which the rest of the app uses.

### 6.2.1 Where a project comes from

When a directory is opened as a project (`buildFromDirectory`), the first match wins:

1. `codepointer.json` in the directory (the file is read; see 6.2.2).
2. `CMakeLists.txt`: a CMake project.
3. `meson.build`: a Meson project.
4. `Cargo.toml`: a Cargo project.
5. `go.mod`: a Go project.
6. `workspace.blood`, then `package.blood`: a Blood project (only in the Blood port so far).
7. None of the above: a bare project with only a source directory, no tasks and no
   executables.

When a file is opened as a project (`buildFromFile`), the same checks run on that file name.

A `codepointer.json` that has no executables, or no tasks, is rejected and the search falls
through to the next rule (I-27).

The project's source directory is the directory that holds the file. The build directory
defaults to a fixed subdirectory of the source directory, set by each detector (see 6.2.5).

### 6.2.2 The `codepointer.json` file

The file is JSON. Only the fields below are read. The file name match is case-insensitive.

| Key | Type | Meaning |
|---|---|---|
| `name` | string | Project name shown in the project list. Default: the directory name. Not written back on save (I-28). |
| `build_directory` | string | Build folder. May use variables (6.2.4). |
| `executables` | array | Executables the Run button and the executable menu can start (6.2.3). |
| `tasks` | array | Named commands the Build button and the task menu can run (6.2.3). |
| `activeExecutableName` | string | The executable chosen for the Run button. Remembered across runs. |
| `activeTaskName` | string | The task chosen for the Build button. Remembered across runs. |
| `displayFilter` | string | Comma-separated globs (6.2.2a). Only files that match one of them are listed. Empty: every file is listed. Variables allowed. |
| `hideFilter` | string | Comma-separated globs (6.2.2a). Files and folders that match one of them are left out. Variables allowed. |

Example:

```json
{
  "name": "my-service",
  "build_directory": "${source_directory}/build",
  "executables": [
    {
      "name": "server",
      "runDirectory": "${build_directory}",
      "executables": {
        "linux": "${build_directory}/server",
        "windows": "${build_directory}\\server.exe"
      }
    }
  ],
  "tasks": [
    {
      "name": "build",
      "tooltip": "Compile everything",
      "isBuild": true,
      "runDirectory": "${source_directory}",
      "commands": ["cmake --build ${build_directory} --parallel ${cpu_count}"]
    }
  ],
  "activeExecutableName": "server",
  "activeTaskName": "build",
  "hideFilter": ".git,build,*.o"
}
```

#### 6.2.2a Project filters

The project panel has two filters, stored per project:

- **Show** (`displayFilter`): what to show. Only files that match one of the globs are listed.
  Empty means all files.
- **Hide** (`hideFilter`): what to hide. Files and folders that match one of the globs are left
  out, including everything inside a hidden folder. Hide is applied after Show.

Rules, for both lists:

- Items are separated by a comma or a semicolon. Spaces around each item are ignored, and empty items are ignored.
- Each item is a glob: `*` matches any run of characters within one name, `?` matches one
  character, and `[abc]` matches one character from the set.
- An item without `/` is matched against the file or folder name (`*.o` hides every `.o` file at
  any depth). An item with `/` is matched against the path relative to the project root
  (`docs/*.md` lists only the Markdown files directly in `docs`).
- Matching is case-sensitive on Linux and case-insensitive on Windows and macOS.
- Variables are expanded before the list is split (section 6.2).
- If `hideFilter` is not set, it defaults to `.git,build`. An empty `hideFilter` hides nothing.
- The file name `codepointer.json` is matched case-insensitively.
- The file walk skips folders that the hide list matches, so large ignored folders are never read.
  The filter then applies both lists to every file it finds.

The file list does not set the panel's width: a path wider than the panel scrolls sideways, with a
horizontal scroll bar, and is not shortened. Status: done in svision4 and svision3.

The Project panel has two input lines below the file list, one for Show and one for Hide. Each
shows a placeholder hint with examples. Text typed there applies at once, and it is saved per
project in the global plugin's section of `settings.ini` (section 6.1). It overrides the values in
`codepointer.json` for that project. (Settings in `settings.ini` hold only the keys that plugins
declare, so per-project values do not go there.)

The Project panel is hidden until a project is open. Opening a project shows it. The panel
lists the files relative to the project root, sorted, and selecting one opens it in the editor.

### 6.2.3 Tasks and executables

**Tasks** are named command lists.
- `commands` takes one of three forms:
  - a string: one command, used for linux and windows only (I-26);
  - an array of strings: several commands, run in order, used for linux and windows only (I-26);
  - an object keyed by platform (`linux`, `windows`, `macos`, `freebsd`), where each value is a
    string or an array. An object with a single key is read as if it applied to linux and
    windows, whatever the key is (I-26).
- At run time, the commands for the current platform are joined with ` && ` into one command
  line. If there are no commands for the current platform, the output shows
  "No valid commands for platform X" and nothing runs.
- `isBuild` (default false) marks a build. When a build task exits with code 0, the app
  sends `BuildFinished` and, for auto-detected projects only, re-reads the executable list
  (6.2.5).
- `runDirectory` defaults to the build directory when empty.
- `tooltip` is shown on the task menu entry. It is read on load but not written on save
  (I-28).

**Executables** are named programs to start.
- `executables` maps a platform to the program path or command. The current platform's entry
  is used. If there is no entry for the platform, nothing is started.
- `runDirectory` defaults to the build directory when empty.
- The program runs with its output captured in the output panel when "capture app output"
  is on.

**Actions and shortcuts:**
- Run (Ctrl+R): starts the active executable.
- Build (Ctrl+B): runs the active task.
- The task and executable menus list every entry. The active entry is the one the Run and
  Build buttons use.
- "Run script" appears in the menus for script files (`exe`, `bat`, `cmd`, `ps1`, `com`, `py`,
  `js` are the recognised types).
- Save-before-task (setting) saves modified documents before a task starts.
- Clear (delete build directory) removes the build folder.

**Running through a kit:** when a kit is selected, the command is not run directly. The
kit script is started instead, with `run_directory`, `build_directory`, `source_directory`
and `task` in the environment (section 6.1 and section 4.M9.1). With no kit
selected, the command runs through the platform's command interpreter.

### 6.2.4 Variables

Commands, directories, filters and the build directory can use `${name}`:

| Variable | Value |
|---|---|
| `${source_directory}` | project source directory (the directory holding the project file) |
| `${build_directory}` | the expanded build directory |
| `${cpu_count}` | number of hardware threads, at least 1 |

Rules:
- Substitution repeats up to 10 times, so a variable can contain another variable.
- An unknown name expands to an empty string. A typo gives silent empty output.
- Only `${name}` form is recognised. `$name` is not expanded.

### 6.2.5 Detected projects

Detected projects are marked `autoGenerated` and carry a built-in task list and a directory
layout. Their names end with the type in brackets (for example `my-app (CMake)`).

| Type | Build directory | Tasks | Executables |
|---|---|---|---|
| CMake | `${source_directory}/cbuild` | configure (Debug, Release), build (parallel), build (single thread), and further entries (read the detector for the full list) | one per target found in the CMake file API reply |
| Cargo | `${source_directory}/target` | `cargo build`, `cargo build --release`, update, clean | `cargo run`, plus one per binary from `cargo metadata` |
| Meson | `${source_directory}/mbuild` | setup, build, tests | one per executable target from `meson introspect` |
| Go | none | `go build`, `go fix` | `go run` |
| Blood | `${source_directory}/build` | per package with an `entry`: build, build (release), test; and for the whole project: check, test, lint | per package with an `entry`: `blood run`, and the built program |

A Blood workspace names its packages in `members`, where the last part of a path can be a pattern
(`vendor/*`). A package without an `entry` is a library: it has no build task. The installer of Blood
does not change PATH: a kit does that (section 4.M9.1).

Notes:
- The executable list is refreshed after each successful build task, but only for
  auto-generated projects. A `codepointer.json` project keeps the list it was written with.
- Detected projects set commands for linux, windows and freebsd. They set no macOS commands
  and no macOS executables (I-26).
- The "Edit project" button, when the project has no file, saves the detected project to
  `codepointer.json` in the source directory and opens it. That is the way to turn a detected
  project into an editable one. The save drops `name` and tooltips (I-28).

### 6.2.6 Saving

The save writes the build directory, the executable list, the task list, the active names and
both filters. A task whose commands are the same on every platform is written as one string or
array. Otherwise it is written as a per-platform object. A task with no commands is written with
`commands: null`. `name` and `tooltip` are not written (I-28).

### 6.2.7 Behaviours a port must keep

- Plain text commands and platform objects both work, and the platform key is honoured.
- A project file with executables but no tasks, or tasks but no executables, is accepted.
- Variables expand in build directory, commands, run directories, executables and filters.
- Build success is decided by exit code 0 only.
- The active executable and active task are remembered per project.
- Detected projects provide the built-in task lists above, on every platform the port
  supports, including macOS.
- The "Edit project" button turns a detected project into a file, and the file keeps the name
  and tooltips.

### 6.2.8 Redesign notes

- A project file format is a public interface: changing it breaks every project. The port can
  keep the JSON format as it is, or introduce a versioned format with a converter. Either way,
  keep the variable names, since the file contains them.
- The platform keys are fixed strings. Port them as an enum, and make the loader read every key
  the enum has.
- The detector list (6.2.1) is a rule list. A port can add rules without touching the loader.
- Tasks have no plugin interface today. Other plugins only see the result through the
  `BuildFinished` event. A port that wants plugin-defined tasks needs a registration API.

## 7. Feature parity checklist

Tick each item when the new toolkit implements it and it passes its acceptance check.

### 7.1 Application shell
- [ ] Main window with dockable panels (left, right, bottom) and tabs (single window: the
      parity target)
- [ ] Multiple windows (for the next port: a new requirement, not a parity item)
- [ ] Minimal menu mode (Ctrl+Alt+M): app-menu button on the first tab bar, Alt+M popup,
      tint on the button (section 4.M3)
- [ ] Open files from the command line; open multiple at once
- [ ] Restore full session on start (tabs, order, current tab, cursor, scroll, zoom,
      read-only, splits, panel layout, sizes)
- [ ] Welcome screen when nothing is open; "Show welcome screen" action
- [ ] "Hide menus" toggle (Ctrl+Alt+M): hides menu bar and toolbars, shows the minimal menu
      (section 4.M3). Panels stay as they are.
- [ ] Build variants DEV, CE and OFFICIAL, each with its own binary name, app name, icon
      set, and tint (section 1.1)
- [ ] Settings window generated from plugin config (every key in section 4 editable; section 6.1)
- [ ] Settings saved per plugin group and restored on start; missing keys use defaults;
      Reset to defaults per plugin; plugins notified after OK
- [ ] Plugin enable/disable with persisted state
- [ ] Icon theme fallback when the system has none
- [ ] Native file dialogs by default; option to use the toolkit's own dialogs
- [ ] Optional Windows-style theme with backdrop (Windows)
- [ ] Application close with unsaved-change prompt per document
- [ ] Application quit saves backups of unsaved buffers, without asking
- [ ] Start restores newer backups and untitled backups without asking
- [ ] All app data in `~/.<app name>/` (section 6.0); nothing written to the toolkit's config or data folders
- [ ] Menu and toolbar items contributed by the shell, the current tab and plugins; a tab's
      items are removed when another tab becomes current (section 3, item 8)
- [ ] Minimal menu popup lists the shell, plugin and current-tab items, rebuilt on each open
      (section 4.M3)

### 7.2 Tabs and splits
- [ ] Open, close (middle-click, menu, shortcut), close others, close all
- [x] Tab right-click menu (client menu) (svision3 and svision4)
- [ ] Drag tabs within and between splits; drop indicator
- [ ] Split horizontally; move editor to new split; close empty split
- [ ] Next and previous tab; close current tab
- [ ] Double-click empty tab bar: new file
- [ ] Split sizes saved and restored

### 7.3 Editor: files
- [ ] New file (Ctrl+N) and Save As for untitled buffers
- [ ] Open, save (Ctrl+S), save as, save without formatting
- [ ] Reload file from disk
- [ ] External change detection: silent reload of unmodified buffers; Yes/No prompt (modal
      when focused, banner otherwise) for modified buffers; banner for deleted files
- [ ] Format on save: Never, Always, In projects
- [ ] Trim trailing spaces on save (setting)
- [ ] End-of-line style on save: Unix, Windows, keep original
- [ ] Executable bit for scripts on Save As (non-Windows, `#!` line)
- [ ] Autosave backups every edit burst; restore on next start; delete on save or clean close
- [ ] File dialog filters (C/C++, headers, other sources, text, projects, text images, all)
- [ ] Read-only mode (toggle and locked during reload prompt)
- [ ] UTF-8 text (see I-24)

### 7.4 Editor: editing
- [ ] Undo, redo, cut, copy, paste
- [ ] Delete line, cut line, copy line, paste line (Stage H)
- [ ] Join lines; duplicate selection; move line up and down (Stage H)
- [ ] Toggle comment (per language) (Stage H)
- [ ] Indent and outdent (Stage H)
- [ ] Insert line above and below (Stage H)
- [ ] Change case: upper, lower, capitalize
- [ ] Toggle header/implementation (F4)
- [ ] Find matching bracket; bracket highlighting (setting) (Stage H)
- [ ] Smart home and end (setting)
- [ ] Word wrap (widget width) and soft wrap (settings) (Stage H)
- [ ] Indentation algorithms: None, Normal, C-style, Lisp, Scheme, XML, Python, Ruby, Markdown
      (Stage H: None, Normal and C-style)
- [ ] Line numbers (optional; not required in any release), whitespace display,
      indentation guides, mark current word (Stage H: line numbers and whitespace)
- [ ] Solid edge / margin at column (setting, offset)
- [ ] Minimap: a strip beside the text with the whole document in tiny letters. A box shows the part
      that the editor shows. The selection and the current line have colours of their own. A click
      brings the text there, and the box can be dragged. A long document scrolls in it together with
      the editor. View > Minimap, a setting that is on by default; a narrow editor has none.
      While it is shown, the editor has no vertical scroll bar.
- [ ] Mark area, folding area, frame (as visible toggles)
- [ ] Editor zoom (in, out, reset) (Stage H)
- [ ] Theme chooser and theme files; font chooser (Stage H: font chooser, one light and one dark
      theme)
- [ ] Syntax highlighting by language, updated while typing (Stage H)
- [ ] Marks on text by severity and owner; they move with the text (Stage H)
- [ ] Gutter with columns that can be hidden (Stage H)
- [ ] Popup at a text position that leaves the focus in the text (Stage H)
- [ ] Edits from outside as one undo step, refused when the text has changed (Stage H)

### 7.5 Editor: navigation and search
- [x] Find (form), find next, find previous, replace (section 4.M7.3a)
- [x] Go to line (section 4.M7.3a)
- [ ] Search history shared across editors
- [ ] Bookmarks: toggle, next, previous; gutter marks (Stage H)
- [ ] Folding: fold, unfold, fold top-level, unfold all, toggle
- [ ] Session cursor and scroll position per file

### 7.6 Editor: language intelligence
- [ ] Diagnostics: gutter and inline, by severity, grouped by owner
- [ ] Hover tooltips (variable and keyword)
- [ ] Completion popup with exclusive mode
- [ ] Signature help and call tips
- [ ] Code-action marker in gutter; "Fix available..." menu; apply actions (cross-file)
- [ ] Format code (reformat) action
- [ ] Follow symbol (menu when several)
- [ ] Find all references (menu; results panel)
- [ ] Rename symbol (inline and dialog; cross-file)
- [ ] Build issues decorate open editors

### 7.7 Previews and viewers
- [ ] Markdown preview (toggle, auto preview setting)
- [ ] Editor/preview split: either side can be hidden by a command (new requirement; not in the
      current app, see I-29), and the split position is kept between sessions
- [ ] SVG preview; XPM preview
- [ ] JSON, TOML and INI tree preview; XML tree preview
- [ ] Qt UI form preview with "open in designer" button
- [ ] Image viewer: zoom in, out, fit, original; copy name and path
- [ ] Hex viewer: find, replace, copy and paste as binary and as hex; copy name and path
- [ ] Reopen banner: not required. It only chose between editors (section 4.M6).

### 7.8 Projects and build
- [ ] Recognise CMake, Cargo, Go, Meson, and codepointer.json projects (svision3 and svision4)
- [ ] Open directory as project; add existing project; close project; clear (delete build dir)
      (svision3 and svision4)
- [ ] Project switcher; persisted open directories (svision3 and svision4)
- [ ] Project file watcher reloads on change (svision3 and svision4)
- [ ] Tasks: run task (build), run button for active executable (svision3 and svision4)
- [ ] Menus listing all tasks and executables; active selection remembered per project
      (svision3 and svision4)
- [ ] Save-before-task (setting) (svision3 and svision4)
- [ ] Run in PTY; stop running task; release PTY (svision3 and svision4)
- [ ] Console output panel; black console (setting); console font (setting)
- [x] Project file tree filters per project: show and hide comma-separated globs (6.2.2a)
      (svision3 and svision4)
- [ ] Project filters: variable expansion (section 6.2) (svision3 and svision4)
- [ ] Issues panel: warnings, errors, others toggles; sorted; click jumps to source
      (svision3 and svision4)
- [ ] Output click scrolls the output panel (ScrollOutput) (svision3 and svision4)
- [ ] Compiler decoders: GCC/Clang, MSVC, Cargo, Go, generic (svision3 and svision4), Blood (Blood port)
- [ ] Kits: detect MSVC, MinGW, GCC, Clang, Rust, UI-designer installs; rescan; recreate;
      open folder; edit kit
- [ ] Run script action for script files (svision3 and svision4)
- [ ] Project search: path, pattern, include, exclude; whole words, case, regex, collapse
  (done in svision3 and svision4)
- [ ] Project tree with file filter (show and hide)
- [ ] Extra PATH entries for tasks (setting) (svision3 and svision4)
- [ ] Open designer from selected kit

### 7.9 Language servers
- [ ] Bundled definitions for clangd, gopls, pylsp, rust-analyzer, sourcekit-lsp,
      typescript-language-server, bash-language-server, yaml-language-server,
      json-language-server
- [ ] User definitions file; download of definitions when missing; extra binary paths
- [ ] One server per project root and server id; start on demand; restart; stop all
- [ ] Progress reporting per root
- [ ] Diagnostics publish, clear stale entries
- [ ] Completion, hover, signature help, definition, references, code actions, rename,
      document symbols
- [ ] Debug panel: trace, status, capabilities, documents, recent stderr, restart
- [ ] Missing server reports a clear message

### 7.10 Symbol index fallbacks
- [ ] ctags: load tags per project; rebuild on build finish; symbol info and keyword tooltips
- [ ] ctags binary setting; download on Windows

### 7.11 Formatting
- [ ] Built-in formatter table (14 entries; section 4.M12)
- [ ] User formatter definitions with watch and reload
- [ ] Extra search paths; ignored files list
- [ ] Format runs on thread pool and does not block the UI

### 7.12 Git
- [x] Log for current file and for the project; graph column; details and per-file diffs (svision3
      and svision4)
- [x] Diff for current file; revert current file (svision3 and svision4)
- [x] Commit tab: status table; diff preview; message editor; revert selection; commit;
      push; amend (svision3 and svision4)
- [x] Create, delete, checkout branch; refresh branch list (svision3 and svision4)
- [x] Stash and stash pop (I-05) (svision3 and svision4)
- [x] Git binary setting (default on PATH) (svision3 and svision4)
- [x] The message that was not committed survives a restart (svision3 and svision4)

### 7.13 Terminal
- [x] Toggle terminal from File menu (svision3 and svision4)
- [ ] Shell in PTY on Linux, macOS, FreeBSD, Windows (ConPTY) (svision3 and svision4: run on
  Linux only)
- [ ] Font, theme file (choose), prompt preview (svision4: font only; svision3: font size
  only)
- [x] Copy on select; paste on middle-click; triple-click line select (svision3 and svision4)
- [ ] Audio and visual bell (svision3 and svision4: visual only)
- [ ] Initial directory setting; antialiasing setting (svision3 and svision4: directory
  only)

### 7.14 Help, updates and misc
- [ ] About dialog; visit homepage; about third-party components
- [ ] Check for updates (manual and scheduled: never, every time, daily, weekly)
- [ ] Update channel: stable or testing
- [ ] Download and install update (see I-06 for integrity)
- [ ] Updates disabled by build flag
- [ ] Install desktop file (Linux)
- [ ] Command palette: quick open (Ctrl+P; done in svision3 and svision4), commands (Ctrl+Shift+P)
- [ ] Global keyboard shortcuts for every action above

---

## 8. Redesign guide

### 8.1 What the new toolkit must provide
- An editor component that provides the features in section 4.M7, reached through the
  interface in section 4.M5. The editor is swappable: the document layer talks only to that
  interface, so a component can implement a subset of the features in the first alpha.
  - **First alpha:** the **Alpha** features in section 4.M7. The **Parity** features may be
    deferred, and the checklist should mark them as deferred rather than missing.
  - **Code editor:** needed from Stage H on (section 11), which lists what it must do. One option,
    which we recommend considering, is Scintilla: it provides incremental highlighting, folding, markers, indicators, call
    tips, autocompletion and bracket matching behind one component, which covers most of the
    **Parity** features. Any component that meets section 4.M7 is acceptable.
- A dockable panel system with persisted layout.
- Tabs with drag-and-drop, and split panes.
- A terminal emulator widget with a PTY backend.
- Menus, toolbars, context menus, keyboard shortcut registry, and a fuzzy palette.
- Trees, tables and lists with models that do not block the UI for large data.
- Rendering for Markdown, SVG and images; a hex view; a JSON/XML tree.
- File watching, process launching with streams, clipboard, native dialogs.
- HTTP download and an installer step for updates.

### 8.2 Recommended architecture
1. **Headless services first.** Port these as libraries with no UI:
   LSP client, ctags parser and runner, formatter runner, git runner and parsers,
   compiler-output decoders, kit detector, project file parser, update manifest parser,
   session and settings serialisation.
2. **Typed command bus.** Replace string keys with typed request/response and typed
   events. Keep the priority-based routing for requests, and add a multi-subscriber event
   channel (fixes I-03 by design).
3. **Document model separate from view.** Split `qmdiEditor` into: a document model (file
   I/O, dirty state, backup, watch, format-on-save policy), a view controller (bars,
   banners, menus), and an editor adapter (the M5 interface).
4. **Plugins as modules with a registry.** Keep enable/disable and per-plugin settings.
   Keep the registration order as an explicit priority list.
5. **Async everywhere the UI waits.** Formatting, git, project search, ctags scan and
   build output parsing run off the UI thread and post results back.


### 8.4 Places to update the program (extension points)
- **Formatters:** add an entry to `indenters.json` (no code change).
- **LSP servers:** add an entry to `lsp-servers.json` (no code change).
- **Kits:** add detection logic in the kit detector.
- **Project types:** add a `tryGuessFrom*` function and a `canLoadFile` branch in
  `ProjectBuildConfig`, plus its output decoder.
- **Compiler output:** add a detector class in `CompilerOutputDecoders`.
- **Preview types:** add a `PreviewType` and a renderer in `TextPreview`.
- **Editor settings:** add a `CONFIG_DEFINE` key and a menu entry.
- **Update channel or manifest:** `help_plg.cpp` (URL and channel names) and the release
  `updates.json`.

---

## 9. Known issues and fix list

Each item was confirmed by reading the code at this snapshot unless marked "to verify".

| ID | Severity | Area | Where | Problem | Fix |
|---|---|---|---|---|---|
| I-01 | High (data) | Editor save | `src/widgets/qmdieditor.cpp:661-662` (`saveClientContent`) | Deletes the autosave backup, then calls `doSave()`. If the save fails or is cancelled (for example, Save As is cancelled for an untitled buffer), the only copy of the unsaved text is gone. | Delete the backup only after a successful write. |
| I-02 | Medium | Editor save | `qmdieditor.cpp:2453` sets `setModificationsLookupEnabled(false)`; early returns at `:2485-2489` (open failure) and `:2497-2499` do not restore it | After a failed save (for example permission denied), modification tracking stays off and the file is no longer watched, so external changes go unnoticed until the next successful load or save. | **Fixed:** `RestoreModificationLookup` scope guard in `saveFile` restores the lookup state on every return. |
| I-03 | High (confirmed by code reading; to verify at runtime) | Command bus | `lib/qmdilib/demos/plugin-demo/pluginmanager.cpp:814-845` (single best handler); `src/plugins/LSP/LspPlugin.cpp:1231-1234` claims `ProjectLoaded`, `ProjectRemoved`, `ProjectConfigChanged` at High | The bus calls only the highest-priority handler, so "broadcast" events never reach CTags (Medium) while LSP is enabled. CTags' ProjectLoaded handler (tags loading) is therefore skipped. | Add a multi-subscriber event channel. Verify by opening a project with ctags installed and LSP enabled. |
| I-05 | Low | Git | `src/plugins/git/GitPlugin.cpp:126-157` | The "git stash" menu item has no handler. Its tooltip reads "tash away changes…". | Connect the action to `git stash`, or remove it. Fix the typo. |
| I-06 | High (security) | Updates | `src/plugins/help/help_plg.cpp:531-537`; `updates.json` | The installer is downloaded and run with no checksum or signature in the manifest. The Windows entry is `"mandatory": true`. | Publish a SHA-256 (or signature) per asset in `updates.json` and verify before running. |
| I-07 | Low | Editor menus | `qmdieditor.cpp:509` and `:519` | "Delete line" is added to the text operations menu twice. | **Fixed** in commit `a4aaa26`. |
| I-08 | Low | i18n, typos | `src/plugins/SplitTabsPlugin/SplitTabsPlugin.cpp:85-86` (no `tr()`); `ProjectManagerPlg.cpp:1938` ("Run script", no `tr()`); `qmdieditor.cpp:1397` ("Lisp based indentatio"); `GitPlugin.cpp:140` ("tash away") | Untranslated strings and typos. | Wrap in `tr()` and fix the spelling. |
| I-09 | Nit | Editor state | `qmdieditor.h` `StateConstants::TEXT = "scroll"` | Unused constant with the same value as `SCROLL`. | Delete it. |
| I-10 | Medium | Config | repo root `codepointer-config.toml` (untracked); header comments describe a per-developer config | Not read by any code. The repo copy is not valid TOML (`Args=["codepointer": "blablabla"]`). Per-project settings are still global (`ProjectManagerPlg.h:78`, FIXME). | Implement the file or drop the design. Fix or delete the sample. |
| I-11 | Low | Build | `lib/md4c`, `lib/cmark`, `lib/qlitehtml` | Not referenced by `CMakeLists.txt`. The 0.2.0 release notes mention a pending markdown upgrade. | Either wire in the renderer and delete the unused libraries, or delete them now. |
| I-13 | Low | Config | `src/plugins/help/help_plg.h:35` (FIXME) | Timestamp is stored as a string because the config layer cannot round-trip 64-bit values. | Store seconds as an integer through the settings layer, or document the workaround. |
| I-14 | Medium (to verify) | Projects | `ProjectManagerPlg.cpp:569` (FIXME "if the task gets deleted") | A running task may refer to a deleted task object. | Keep a copy of the task, or hold a stable id. |
| I-15 | Low | Projects | `ProjectManagerPlg.cpp:723` (FIXME) | No API to read selected text from a client, so run-selection features are missing or use a workaround. | Add a selection API to the client contract. |
| I-16 | Low | Git | `GitPlugin.cpp:69` (TODO) | Git is found by name on PATH only. | Probe known install locations and allow an override (the `GitBinary` setting exists). |
| I-18 | Low | Editor | `qmdieditor.cpp:1543` (FIXME "becoming an on-modified function"); `:1986` (FIXME: get list from highlighter); `:3058` (FIXME: implement or remove) | The editor widget has grown into several roles. | Split as in section 8.2. Decide on `:3058`. |
| I-20 | Low | Kits | `kitdetector.cpp:144` (TODO: ANSI only), `:285` (FIXME ARM detection) | Output is parsed as ANSI only. ARM detection is unverified. | Test with real tool output on ARM. |
| I-22 | Low | Plugin host | `handleCommandAsync` returns a default future when no plugin handles a command (`pluginmanager.cpp:848`) | To verify: callers that wait on this future may hang. | **Fixed:** `PluginManager::handleCommandAsync` returns `QtFuture::makeReadyValueFuture(CommandArgs{})` when no plugin handles the command (`pluginmanager.cpp`). |
| I-24 | Medium (product gap) | Editor | `README.md` ("Supports only UTF8") | Only UTF-8 is supported. | Decide on encodings (detect, open, save with original). Parity today means UTF-8 only. |
| I-25 | Low | Config | `texteditor_plg.cpp:65` (`AutoReload` item), `texteditor_plg.h:28` | The `AutoReload` setting was defined but no code read it; unmodified buffers always reloaded silently. | **Fixed:** the setting is copied to `qmdiEditor::autoReload` and checked in the external-change handler (`qmdieditor.cpp`, file-change timer). On: silent reload of unmodified buffers. Off: a prompt. |
| I-26 | High | Projects | `ProjectBuildConfig.cpp:174` (`arePlatformCommandsIdentical`), `:187` (`parsePlatformCommands`), `:607-641` (task `commands` parsing: string, array, single-key object), `:726` (`updateBinariesCMake`, only linux and windows keys) | No code path ever sets a `macos` key. Auto-detected projects have no tasks or executables on macOS. In a `codepointer.json`, a commands object with a single key is always applied to linux and windows, whatever the key is, so `{"macos": "make"}` gives no macOS command. String and array commands are also stored only for linux and windows, so a saved project loses its FreeBSD and macOS commands on reload. | Store commands and executables for every platform key (`macos`, `freebsd`), and read the key of a single-key object instead of assuming linux and windows. |
| I-27 | Medium | Projects | `ProjectBuildConfig.cpp:681-683` (`buildFromJsonFile` returns nothing when `executables` or `tasks` is empty) | A `codepointer.json` with tasks but no executables (or the reverse) is silently ignored, and the project falls back to the auto-detected guess or to a bare directory. | Accept a file with either list empty, and report a parse error to the user when the file is malformed. |
| I-28 | Medium | Projects | `ProjectBuildConfig.cpp:828-898` (`saveToFile`) | Saving does not write `name` or the task `tooltip`. The "Edit project" button saves a generated project to `codepointer.json`, so the project name and tooltips are lost on the next load. | Write `name` and `tooltip` in `saveToFile`. |
| I-29 | Low | Editor | `qmdieditor.cpp:371-385` (splitter and children), `:1236-1244` (preview button), `:1308` (Ctrl+.) | The editor and preview share a splitter, but there is no command to hide the text side, child collapsing is not configured, and split positions are not saved between sessions. | Add a hide command for each side, set the collapse policy explicitly, and save the split sizes with the session state. |

---

## 10. Glossary

- **Client / server:** a document or panel (client) hosted in a tab host (server).
- **Command bus:** named commands routed to the highest-priority plugin.
- **Editor component:** the widget that edits text, behind the editor interface (section 4.M5).
- **Kit:** a detected toolchain (compiler, build tool, or designer) used by projects.
- **Task:** a named build or run command from a project file.
- **Executable:** a named program to run from a project file.
- **Issue:** a compiler or tool message decoded into file, line and severity.

## 11. Strategy to reproduce a new implementation

Build the new IDE in stages. Each stage ends in a program you can run, and each stage has a
written acceptance check. Do not start a stage until the previous one passes its check. Stages
are UI-first so that progress is visible early; the headless services are ported when the stage
that needs them starts.

A stage is done when every item in its acceptance list is ticked in the section 7 checklist.
The "fix first" items come from section 9. Fixing them before the stage that touches them stops
the port from copying the defect.

### Stage 0 - Baseline and settings manager
1. Run the current app and record its behaviour against section 7.
2. Fix the data-loss defect before porting the code that uses it: I-01 (the backup is deleted
   before a save that can fail). I-02 is already fixed in the current code.
3. Settings manager, so plugins can load and save their state:
   - each plugin declares its settings as typed items: key, type, default and display name
     (section 6.1);
   - a plugin loads its values when it starts and saves them when they change or the app exits;
   - values are stored per plugin, in `~/.<app name>/settings.ini` (section 6.0 and 6.1), and a
     missing key takes its default;
   - a plugin is notified when its values change, so it can apply them without a restart;
   - the store has no UI. The settings dialog is built on it in Stage A.
4. Acceptance: the baseline is recorded, I-01 is fixed, and a test plugin declares a setting,
   changes it, quits, and gets the same value back on the next start. A missing key returns its
   default.

### Stage A - Shell
1. Main window with plugin system, dockable panels (left, right, bottom) and a tab host.
   Tab keys, in a Tabs menu: Alt+1 to Alt+8 select the tab with that number, in tab order.
   Alt+9 always selects the last tab, whatever the number of tabs. A key with no tab to select
   does nothing.
   Window shortcuts win over text input. A key with Ctrl, Alt or Super held runs the window's
   shortcut first (menu accelerators and window commands). Shift counts when the key has no text
   (Shift+F10). Shift with text, such as a capital A, goes to the focused widget as usual. Only if
   no shortcut matches does the focused widget get the key. So Alt+1 selects a tab and never types
   a digit. A shortcut matches its full modifier set: Alt+1 does not match Alt+Shift+1.
2. Plugin contract: registration in a fixed order, enable and disable, and the typed command bus
   from section 8.2. Requests go to the highest-priority handler. Events go to every subscriber.
   This fixes I-03 by design.
3. Settings dialog, built on the Stage 0 settings manager (section 6.1). Plugin settings are
   shown and edited here.
4. File/Open: the user chooses files. The app asks which plugins can handle each file, picks the
   highest score, and adds a widget to the tab.
5. Help: "Open Config File" saves the current settings, then opens `settings.ini` (section 6.0)
   in the text editor. "About" shows the app version, and "About SVision3" shows the toolkit.
6. Session restore: on quit, save the window size and maximized state, and the file-backed
   documents in tab order with the current tab, in the `[global]` section of `settings.ini`
   (section 6.1).
   Every tab is saved in its place: a file as its path, and an untitled tab as `untitled:N`. Restore
   reopens them in that order, so an untitled tab between two files comes back between them.
   On start, restore them before the window is shown. Missing files are skipped. The window
   position is not saved: Wayland does not let a client read or set it. Untitled documents are
   restored in Stage B, from their autosave backups.
7. Acceptance: the section 7.1 shell items, and the 7.2 items for open, close, and next or
   previous tab, and a restart that brings back the same tabs, order, current tab and size.

### Stage B - Basic editor
1. Define the editor interface (section 4.M5). Put a plain text component behind it. The
   document layer talks only to the interface.
2. Text editor plugin: open, save, save as, and new untitled files. Autosave backup and the
   external-change handling from section 4.M4.
   Restore untitled documents from their autosave backups on start, with the session state from
   Stage A item 6. Save, Save As, Close, Undo, Redo and the
   clipboard items are contributed by the document tab, not the shell (section 3, item 8).
3. Acceptance: every **Alpha** item in section 4.M7, and the 7.3 file items that are not
   marked parity. No preview yet.
4. Tab tooltip with the full path, and the tab menu of section 3, item 9.

### Stage C - Previews and viewers
1. Preview beside the editor: Markdown, SVG, XPM, JSON, TOML, INI, XML and Qt UI forms, with the preview
   toggle. Render only while the preview is visible (section 4.M4).
2. Splitter: a command to hide each side, and the split position kept between sessions (I-29).
3. Image and hex viewers, using the file routing from Stage A. The image viewer is read only,
   and its zoom and fit commands are in the View menu. The hex viewer is a read-only hex dump of
   the first 1 MiB, with a note when the file is larger. A file counts as binary when its first
   8 KiB contain a NUL byte; binary files then open in the hex viewer, not the text editor.
   The current hex viewer is a simple text approximation: a read-only text editor shows the dump.
   It is replaced by a proper hex widget in Stage F (item 5).
   Still open from item 1: SVG, XPM and XML previews.
4. Acceptance: section 7.7.

**Status (svision4, `codepointer-svision4`).** Item 1 is partly done: Markdown is shown as a page and
JSON, TOML and INI as a tree, beside the text. Item 2 is done: View > Toggle Preview (Ctrl+Alt+P, Ctrl+.) and
Toggle Editor (Ctrl+Alt+E) hide a side, dragging the handle resizes them, and the settings
`auto_preview` and `preview_split_percent` of the editor plugin keep the default and the split.
The two commands are the tab's: they are in the menu only for a file with a preview. Not done:
SVG, XPM and XML previews, the Preview button, links in the page, and item 3.

### Stage D - Updates and packaging
1. Update check and installer. Fix I-06 (checksums or signatures) before any release.
2. Build variants (section 1.1): one logo set, binary name and tint per variant.
3. Packaging for each target platform.
4. Acceptance: sections 7.14 and 1.1.

### Stage E - Terminal
1. Terminal plugin: a dock containing a terminal built in. PTY support on Linux, macOS, FreeBSD
   and Windows (ConPTY).
2. The plugin API for running commands is a plain command request: program, arguments, folder and
   added environment. When the window is ready, each enabled plugin gets a host object, and keeps
   it to ask for things later; `run` is its first call. A command runs in a terminal panel of its
   own, never in the user's shell. A panel whose command ended is used again; while it is busy, a
   new command gets another panel. A task object (section 6.2.8) can be built on top of the
   request, not the other way round.
3. While the terminal has the focus, Ctrl with a letter, Escape, Tab and the function keys go to
   the program in it: the menu items stay, without those shortcuts. Shortcuts with Ctrl+Shift or
   Alt stay with the window. Ctrl+T always toggles the terminal.
4. Acceptance: section 7.13, and a test plugin can run a command through the API.

**Status (svision4, `codepointer-svision4`).** Items 1 to 3 are done, and a test plugin runs a
command; item 4 is open for the parts listed below. File > Toggle Terminal (Ctrl+T) shows the
terminal in the bottom dock and puts the cursor in it. The shell starts when the panel is first shown, in the
`initial_dir` setting, else the folder of the active project, else the home folder. The
emulator and the PTY come from an existing library. Text is copied on selection and with
Ctrl+Shift+C, and pasted with a middle click and Ctrl+Shift+V. The wheel, the scroll bar and
Shift+Page Up, Page Down, Home and End scroll the history. A program that takes the mouse gets it;
Shift keeps it for the selection. After the program ends, Enter starts it again. The settings are
in the `[terminal]` section of `settings.ini`. The toolkit cannot be woken from another thread, so
a timer looks for output while a program runs, and the window is drawn only when there is some.
It was run on Linux only.
- Not done: theme files, the prompt preview, the audio bell and the antialiasing setting (the
  toolkit has no call for either), and a settings dialog. Right-to-left text is drawn in the
  order it is stored.

**Status (svision3, `codepointer-svision3`).** Items 1 to 3 are done, and a test plugin runs a
command; item 4 is open for the parts listed below. It works as described for svision4 above,
with these differences:
- The emulator is libghostty-vt. It is bundled in `third_party/ghostty-vt`, ready built for
  Linux with glibc (x86-64 and ARM), macOS and Windows (x86-64 and ARM). Any other platform, such
  as FreeBSD, builds it from source, which needs the Zig compiler. Windows uses it as a DLL, which
  is placed next to the program. Only one class uses the library, so it can be replaced.
- The PTY is the app's own: one interface, with one file for Unix and one for Windows.
- No timer looks for output: the thread of the program wakes the window, and only when there is
  some. While the panel is hidden the program runs on, and nothing is drawn.
- A plugin gets the host object at install, and casts it to `CommandHost`.
- A command panel has Close in its context menu.
- Only the font size can be set: the toolkit has no call to choose a font by name.
- It was run on Linux x86-64 only. The code for macOS, Windows and FreeBSD was compiled, not run.

### Stage F - Project navigation and search
1. Open directories as projects, add and close them, and remember them across sessions.
2. Quick navigation to files (Ctrl+P), and the project file tree with show and hide filters
   (comma-separated globs, section 6.2.2a).
3. Project search: path, pattern, include and exclude, and the toggles. It runs on a worker
   thread and is not incremental (section 4.M9).
4. Acceptance: the 7.8 items for projects, the file tree and search.

**Status (svision4, `codepointer-svision4`).** Item 1 is done: File > Open Project makes a
directory the active project and remembers it in the `[global]` section of `settings.ini`, with its Show and Hide values;
the last project is active at start. Projects can be switched and closed. Item 2 is done: the Project panel lists the active project's files with the Show and
Hide filters of section 6.2.2a (the glob rules, `codepointer.json` defaults, pruning of hidden
folders, and the two input lines with hints), and Quick Open is done. Variables in the filters are
expanded. The file list shows whole paths and scrolls sideways, at the
same panel width; it is the app's own widget, as the toolkit's list grows to its widest row. Item 3 is done. Item 5 is not started.
Quick Open and Find in Files work as described for svision3 below, with these differences: Quick
Open is modal, a regular expression sees the whole line, and Find in Files shares the bottom dock
with the output log. The toolkit cannot be woken from another thread, so a timer reads the
search's results, only while a search runs.

**Status (svision3, `codepointer-svision3`).** Items 1 to 3 are done. Item 5 is not started.
- **Quick Open** (File > Quick Open, Ctrl+P) is a small window with a text field and the best 100
  matches. It lists every file of the active project that the Hide filter leaves, whatever the
  Show filter. The typed letters must all be in the path, in order; a match in the file name
  comes before one in the folders. The arrow keys move in the list while the text keeps the
  focus. Enter or a click opens the file. Escape closes the window.
- **Find in Files** (File > Find in Files, Ctrl+Shift+F) is a panel at the bottom, and the same
  command hides it. It starts in the active project's folder, or in the home folder without a
  project. Include and exclude follow the glob rules of section 6.2.2a. Both lists and the
  toggles are kept in the `[search]` section of `settings.ini`. A click on a match, or Enter,
  opens the file with the match selected. Files are read from the disk, so unsaved text is not
  searched. Binary files and links to folders are skipped, a search ends at 10,000 matches, and a
  regular expression sees only the first 4096 bytes of a line.
5. Hex view and edit widget: its own toolkit widget, not a text approximation. It shows offset,
   hex and character columns, moves the caret by byte, and edits bytes in hex and in characters.
   It handles files larger than the 1 MiB shown now, by reading in pages. Find, replace, copy and
   paste as binary and as hex (section 4, hex viewer) are part of it. The hex viewer plugin
   (Stage C, item 3) uses this widget once it exists.

### Stage G - Git
1. Log for the current file, and for the project or a directory. Commit list with the graph,
   and the details with per-file diffs.
2. Diff and revert for the current file.
3. Commit dialog: status table, diff preview, message editor, revert selection, commit, push and
   amend. Branches: refresh, create, delete and checkout.
4. The git binary is found on PATH, with the `GitBinary` setting to override it (I-16). The
   stash menu item is wired or removed (I-05).
5. This stage builds the process runner: it runs a program without a terminal, off the main
   thread, with separate output and errors, a size limit, and a way to stop it. Later stages use
   it too (Stage I for formatters, Stage J for builds). The project list comes from Stage F.
6. Acceptance: section 7.12.

**Behaviour.** Both ports follow these rules.
- **Repository.** The one of the current file, else the one of the active project. Commands run
  one after the other in the background, and nothing can ask a question on a terminal. A push has
  its own queue, since it can take long.
- **Git menu.** Diff File, Log of File and Revert File are there only while the current tab shows
  a file. Log of Project, Commit (Ctrl+Shift+C), Amend, Stash Changes, Stash Pop and Show Git
  Panel are always there. The menu is gone while the plugin is off.
- **Git panel,** on the right, hidden at first. It has the branches, the commits with the graph,
  the message of the selected commit, and its files. Enter or a double click on a commit shows
  all its changes in a tab, and on a file only those of the file. The log ends at 1000 commits. A
  merge is compared with its first parent. A hidden panel runs nothing.
- **Changes** are compared with the last commit, staged or not. They are read from the disk, so
  unsaved text is not in them. The tab is read-only, with a colour behind added and removed
  lines, and has Find, Go to Line and Copy. The same changes are shown in the same tab.
- **Commit tab,** one for each repository. Only the checked files are committed, as they are on
  the disk. What was staged elsewhere stays staged. A merge is the exception, since git commits
  it as a whole: the checked files are staged first, then everything staged is committed.
- **Amend** loads the last message when the message is empty. Without checked files it changes
  only the message.
- **Push** publishes a branch that has no upstream yet, under its own name. Force refuses to
  replace commits that were not fetched (`--force-with-lease`).
- **Questions.** Revert, push and deleting a branch ask first. Revert says which new files it
  deletes. A branch that is not merged is deleted only when that is chosen as well.
- **Stash** takes the changes of files git knows, not the untracked ones.
- **State.** A message that was not committed is kept in the `backups` folder and comes back with
  the commit tab. Tabs with changes and commit tabs are not restored on start.
- **Setting.** `[git] binary`, default `git`. On Windows the usual install folders are tried
  before PATH.

**Status (svision3, `codepointer-svision3`).** Items 1 to 6 are done. It was tested on Linux only;
the Windows and macOS process code compiles.

**Status (svision4, `codepointer-svision4`).** Items 1 to 6 are done. It was tested on Linux only;
the Windows and macOS process code compiles.

### Stage H - Code editor
The plain text component of Stage B is enough up to here, and not beyond. Language servers,
formatters and build issues all need an editor that can color text, mark it, show a popup in it
and take edits from outside. This stage puts a usable code editor behind the same editor
interface (section 4.M5), so the document layer, the tabs and the find form stay as they are.

1. Choose the component first: an existing one, or one of our own. Write the choice and its
   reason here before building. It must be able to do all of items 2 to 6. Try the hard parts in
   a small program first: a colored 50,000 line file, the gutter, and a popup at the cursor.
2. **Text model.** It can be tested without a window.
   - A change tells which range was replaced and with what, and gives the text a new version
     number. A language server is sent these changes.
   - Positions convert between a byte offset, a line and column, and the UTF-16 columns that
     language servers use by default.
   - A list of edits from outside is applied as one undo step. The cursor and the scroll position
     stay at the same text. Edits made for an older version of the text are refused.
3. **View.** A fixed-width font that the user can choose, tab width, word wrap, current line,
   matching brackets, visible white space, and zoom. Only the visible lines are laid out and
   painted, so a large file scrolls and types as fast as a small one.
4. **Syntax highlighting** by language, chosen by file extension, with colors from a theme that
   has a light and a dark form. After an edit, only what changed is colored again, and typing
   never waits for it.
5. **Marks and popups,** which later stages fill:
   - marks on ranges of text: an underline or a background, by severity and owner. They move with
     the text when it is edited, and one owner's marks can be replaced without touching others;
   - a gutter with columns for line numbers, marks and folding. Clicks in it are reported. Each
     column can be hidden, and line numbers stay optional;
   - a popup at a text position, for completion, signature help and hover. The text keeps the
     keyboard focus, and the popup may take the arrow keys, Enter, Tab and Escape;
   - the text position under the mouse, for hover and for Ctrl+click.
6. **Editing commands:** automatic indent (none, normal and C-style first), indent and outdent,
   toggle comment, the line commands of section 7.4, and bookmarks. Folding and the other indent
   rules may follow later.
7. The tabs with changes and the commit tab of Stage G use the same component, read-only, in
   place of their own coloring.
8. Acceptance: the items marked "(Stage H)" in sections 7.4 and 7.5. All earlier editor items
   still pass: save, backup, external changes, find, session restore.

**The choice (Blood port): Scintilla, with Lexilla for the languages.** It does items 2 to 6, its
license allows it, and writing the same ourselves is far more work. It is a plugin of its own, the
Code Editor, beside the plain Text Editor:

- Which one opens a file is decided when the file is opened, by score (section 4). The Code Editor
  wins for a text file. An empty file, a new document, and a file with a lone carriage return go to
  the Text Editor. With the Code Editor plugin turned off, every file does.
- The menu item View > Code Editor changes the editor of the current tab. The text, the cursor and
  the unsaved state stay. The undo history starts again.
- The document layer keeps its own copy of the text, and the code editor reports every change to it.
  So saving, backup, find, the preview and the session do not know which editor is used.
- Its settings are in the section `code`: `enabled`, `line_numbers`, `folding`, `wrap`,
  `whitespace` and `current_line`.

**Status.** The Blood port has items 1 and 3 and most of 4; see its README. svision3 and svision4 have
not started: they use the multi-line text widget of their toolkit. It has one font and one color for
the whole text, no word wrap, no marks or gutter that the app can use, no popup at the cursor, and it
does not tell what an edit changed. The plain Text Editor of the Blood port has the same limits.

### Stage I - Language and tool services
Needs the code editor of Stage H. Do not start it on the plain text component.
1. Language servers: the headless client (section 4.M10) with diagnostics, completion, hover,
   definition, references, code actions and rename.
2. ctags (section 4.M11) and the formatter table (section 4.M12).
3. These can be built in parallel once Stage H is done.
4. Acceptance: section 7.6 for language features, except build issues, and 7.9 to 7.11.

### Stage J - Build
1. Project manager reads the build configuration, `codepointer.json` (section 6.2.2).
2. If no project file is found, detect the project in the order given in section 6.2.1:
   CMake, Meson, Cargo, then Go. Auto-created projects get the built-in tasks and executables
   (section 6.2.5).
3. Add support for kits (section 4.M9.1). Recreate deletes only files the generator wrote
   (I-30).
4. Run the task selected through a kit. The task runs through the process runner of
   Stage G or in a terminal (Stage E), output goes to a panel, and compiler output is decoded
   into issues (section 4.M9).
5. Fix first: I-26, I-27 and I-28, which all concern the project file.
6. Acceptance: the 7.8 items for build, run, issues and kits, and build issues in the editor
   (section 7.6), which use the marks of Stage H.

This stage needs nothing of Stages H and I except those marks, so it can be built before them.

**Behaviour.** These rules add to section 6.2.
- **Project panel.** Above the file list: a list of the open projects, the Build button with the
  list of tasks, the Run button with the list of programs, and a line with the last result, such
  as "cargo build: failed with code 101 in 3 s, 2 errors". While something runs, its button says
  Stop. The rows are hidden for a project that has nothing to build or run. A long name does not
  widen the panel.
- **Project menu.** Build (Ctrl+B), Run (Ctrl+R), all tasks, all programs, Run Script, Issues, Edit
  Project File, Delete Build Folder and Close Project. Choosing a task in the menu runs it and
  makes it the chosen one. The choice is saved per project in `settings.ini`, not in
  `codepointer.json`. While a terminal has the focus, both keys go to the program in it.
- **Output.** A task runs in the "Build" terminal and a program in the "Run" terminal, so both can
  run at the same time. Starting a second one of the same kind asks whether to stop the first.
  Enter in a terminal that ended runs the same command again.
- **Stop** does what Ctrl+C does. A second Stop cuts the program off.
- **Issues** are read from the text of the terminal, once a second while a task runs and at its end.
  The same issue is listed once. Errors come first, then warnings, then the rest. When a task fails
  with errors, the Issues panel replaces the output. A click opens the file at the line, and
  scrolls the output to it.
- **Programs of a detected project** come from the build system, asked in the background: when the
  project is opened, and after a build that worked.
- **Hide list.** A detected project hides its own build folder by default: `target` for Cargo,
  `cbuild` for CMake and `mbuild` for Meson.
- **Delete Build Folder** shows the full path and asks first. It refuses a folder that is outside
  the project or is the project itself.
- **Edit Project File** writes `codepointer.json` for a detected project. It never replaces one.
- **A broken project file** is reported with its line, and the detected project is used instead.
- **Run Script** also knows `.sh`.
- **Settings.** `[build] save_before_task` (default on) and `extra_path`, folders put before those
  of PATH.

**Status (svision4, `codepointer-svision4`).** Items 1, 2, 4 and 5 are done. It was tried with real
CMake, Meson and Cargo projects on Linux. A Go project was not run. Not done: kits (item 3), issues
in the editor (they wait for Stage H), and the console colour and font settings: the output uses
those of the terminal.

**Status (svision3, `codepointer-svision3`).** Items 1, 2, 4 and 5 are done, and work as described for
svision4. It was tried with real CMake, Meson and Cargo projects on Linux. The Windows sources were
only compiled. The same parts are not done.

### Status of the Blood port
The Blood port (`codepointer-blood`) is at the same step as the other two:
- **Stages 0, A and B** are done, except for the maximized state. A backup that cannot be written is
  told in the Output panel, and closing then stops once with a message, so no text is lost
  silently. The next close goes through.
- **Stage C** is done as far as in svision4: Markdown as a page, and JSON, TOML and INI as a tree. A
  binary file is refused with a message.
- **Stage D** is not started.
- **Stages E, F and G** are done as in the other ports. Item 5 of Stage F, the hex widget, is not
  started.
- **Stage J** is done, except for kits and issues in the editor. It was tried with a CMake project.
- **Stages H and I** are not started.

It was tried on Linux only. Its toolkit has no file dialogs there, so the app has its own, which also
chooses the folder of a project. Its two extra settings are in the `[global]` section: `theme` (`dark`
or `light`) and `hide_menus`, which keeps the minimal menu mode.

### Rules for every stage
- Add the acceptance items to the checklist as the stage starts, so the checklist is the single
  record of what is done.
- Record anything a stage leaves out as deferred, not missing. The Alpha and Parity labels in
  section 4.M7 say what may wait.
- Do not add a feature that is not in section 7 unless it is written into this document first.

## 12. Update system

This section defines the update system. The original app's behaviour is in M15 (update checks).
The redesign keeps the same user settings and fixes the integrity gap in I-06.

### 12.1 Scope

- **Check:** fetch the update manifest over HTTPS, compare its version with the running build,
  and tell the user when a newer version exists.
- **Download and install:** fetch the installer for this platform, verify it, then start it. This
  is out of scope for the first update release. Until it exists, the notification opens the
  download page in the browser. Installing comes with Stage D item 3 (packaging).
- **Not in scope:** delta updates, automatic restarts, and update channels other than stable and
  testing.

### 12.2 Manifest

The manifest is one JSON file, at this URL unless the build overrides it:

    https://raw.githubusercontent.com/codepointerapp/codepointer/refs/heads/main/updates.json

Format:

```json
{
  "format": 2,
  "channels": {
    "stable": {
      "windows": {
        "version": "1.2.0",
        "download-url": "https://.../codepointer-1.2.0-setup.exe",
        "download-page": "https://.../releases/tag/v1.2.0",
        "sha256": "<64 hex characters>",
        "changelog": "<p>HTML</p>",
        "mandatory": false
      },
      "linux": { "version": "...", "download-page": "...", "changelog": "..." },
      "osx": { "...": "..." }
    },
    "testing": { "...": "same shape as stable" }
  },
  "signature": "<base64 Ed25519 signature of the canonical JSON of 'channels'>"
}
```

- `format` is the manifest version. A client reads only `format` 2 and ignores a higher number,
  so an old client does not misread a new file.
- The platform keys are `windows`, `osx` and `linux`, the same as the original file.
- `version` follows section 12.3. `download-page` is required. `download-url` and `sha256` are
  required once download and install exist (12.6), and are ignored before that.
- `mandatory` is kept from the original format. It must not block the app in this first version.
  A mandatory update shows the same dialog, with "Later" removed. The app does not close itself.
- `changelog` is HTML, shown in the dialog with no scripts or remote content.

### 12.3 Versions

- A version is `MAJOR.MINOR.PATCH` with an optional pre-release suffix: `1.2.0`, `1.2.0-testing.3`,
  `1.3.0-rc1`. The build's version comes from CMake (`CODEPOINTER_VERSION`).
- Comparison: compare MAJOR, MINOR and PATCH as numbers. A version with no suffix is newer than
  the same version with one (`1.2.0` > `1.2.0-rc1`). A suffix compares by its letters first, then its
  numbers as numbers, so `rc10` > `rc2`. This matches the original `compareVersions()`.
- A `DEV` build (section 1.1) compares its own version with the manifest, and its variant suffix
  does not count. A DEV build checks only when the user enables checks, and its default is never.
- A manifest entry that does not parse, or has a lower version, is ignored without a message.

### 12.4 Schedule and settings

Settings are stored in `~/.<app name>/settings.ini`, section `updates` (section 6.0):

| Key | Type | Values | Default |
|---|---|---|---|
| `check` | string | `never`, `every_start`, `daily`, `weekly` | `daily` (`never` for DEV) |
| `channel` | string | `stable`, `testing` | `stable` |
| `last_check` | string | seconds since the Unix epoch | empty |
| `skipped_version` | string | a version the user chose to skip | empty |

- At start, a check runs when `check` is `every_start`, or when `last_check` is older than one day
  (`daily`) or one week (`weekly`). `never` never checks at start.
- A manual check (Help, Check for Updates) always runs, whatever the schedule.
- A version in `skipped_version` is not offered again. A newer version is offered as normal.
- `last_check` is written after each check that got a valid manifest, not after a failed one.
  A failed check is retried on the next start.

### 12.5 Flow

1. The check runs on the network thread (`net::get_async`). Nothing blocks the UI.
2. The response is parsed on the main thread. A network error, a non-2xx status, an invalid
   manifest or a missing platform entry all end the check. A background check ends silently. A
   manual check shows a message with the reason.
3. If the version is newer than the build and not skipped, the update dialog opens. It shows the
   new version, the channel, and the changelog, with three choices:
   - **Download:** opens `download-page` in the browser (`svision3::Desktop::open_url`). Later
     versions of the app replace this with an in-app download (12.6).
   - **Later:** closes the dialog. The dialog opens again on the next check.
   - **Skip this version:** writes `skipped_version`.
4. If the version is not newer, a manual check shows "You have the latest version". A background
   check shows nothing.
5. A check never runs while a modal dialog is open. It waits until the dialog closes.

### 12.6 Download and install (later)

This is the target design. It is not part of the first update release.

1. Download `download-url` to `~/.<app name>/updates/` with a temporary name.
2. Verify the file's SHA-256 against `sha256`. A mismatch deletes the file and shows an error.
3. Verify the manifest signature (12.7) before using any value from it. This is required before
   the first release.
4. Start the installer for the platform: the Windows setup program, the macOS disk image, or the
   Linux AppImage replacement. The app then quits so the installer can replace it.

A Flatpak build never checks (12.8). Its updates come from the store.

### 12.7 Integrity (I-06)

- A SHA-256 hash in the same file as the download only protects against a corrupted download. If
  the server is compromised, the attacker sets both. So the manifest must be signed.
- The signature is Ed25519. The public key is compiled into the app. The private key stays with the
  release process. The client rejects a manifest whose signature does not verify, and it uses no
  value from an unsigned manifest.
- Key rotation: a new key is added to the app in a release before the old key is retired.
- This is required before any release that offers a download (12.6). Until then the update system
  only offers the download page, so an unsigned manifest can only send the user to a web page.

### 12.8 Build options

- `CODEPOINTER_DISABLE_UPDATES` (set by the Flatpak build): no check, and no update menu item.
  The original build flag is kept with the same name.
- `DEV` builds: checks are off by default (12.4). The Help menu item is still present, so a
  developer can test the dialog. There is no separate debug menu item.
- The manifest URL and the public key are per build. A CE build uses its own manifest URL, so a
  CE user is not offered an OFFICIAL build.

### 12.9 Privacy and network

- A check sends a GET request with a `User-Agent` of `CodePointer/<version>`. It sends no user
  name, machine id, or project data. The request is made with TLS only; a plain HTTP URL is refused.
- The request timeout is 10 seconds (the toolkit default).

### 12.10 Checklist

- [ ] Manifest parse: `format`, platform entry, `version`, `download-page`, `changelog`, `mandatory`
- [ ] Version comparison, including suffixes, and DEV builds
- [ ] Settings `check`, `channel`, `last_check`, `skipped_version`, with the defaults in 12.4
- [ ] Start check follows the schedule; manual check always runs
- [ ] Dialog with Download, Later and Skip this version; mandatory has no Later
- [ ] A check never opens over a modal dialog
- [ ] Network errors are silent at start and shown on a manual check
- [ ] `CODEPOINTER_DISABLE_UPDATES` removes checks and the menu item
- [ ] Download, SHA-256 check, signature check, install (12.6, later)
