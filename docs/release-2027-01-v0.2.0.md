**Full Changelog**: https://github.com/codepointerapp/codepointer/compare/v0.1.9...v0.2.0-beta3

New year, the IDE continues to evolve. The terminal component got updated, the
editor component got redesigned.

Unrelated, Jetbrains started [re-thinking how their IDE is working](https://blog.jetbrains.com/blog/2026/12/15/redefining-the-ide-intelligence-delivered-everywhere/),  and it seems people are not happy, calling it the editor is [a 2nd class citizen](https://www.reddit.com/r/Jetbrains/comments/1yme16g/jetbrains_vision_of_making_the_editor_a_second/). This means there is a need for a classical IDE experience, which I hope this IDE  will eventually fill in.

Note the button on the top right - this will open Qt designer from the selected KIT, this will let you choose which Qt version you want to edit with (I found out that different Qt versions would generate different XML files)

![Codepointer previewing Qt UI files](docs/codepointer-v0.2.0-preview-ui.png)

In this example a new file was saved and the Qutepart component can handle it better than the plain text component.

![Codepointer asking to reload to get a new editor](docs/codepointer-v0.2.0-choose-editor.png)


References show the containing line:
![Codepointer asking to reload to get a new editor](docs/codepointer-v0.2.0-references.png)


Major changes:

* [Kodoterm](https://github.com/diegoiast/KodoTerm/) - the terminal widget got lots of updates:
   * FreeBSD support
   * Windows ARM64 got validated and is tested on every commit
   * Scrolling got fixed (thanks peppa122333-sys)
   * Quoting on Windows got fixed (thanks peppa122333-sys)
* Official builds for FreeBSD.
* The code editor component got abstracted: the editor is chosen at runtime.  You can see it in action - create a new file (control+n) and then save it as  a C++ file - you will get prompted to re-open it on another editor.  The goal of this feature is to have pluggable editors at runtime (testing scintilla for example).
* I am working on an upgrade to the markdown display (see it worked on https://youtu.be/2ZMacZoEf7M)  still not merged.
* QtUI preview. You can edit Qt UIC files in the IDE. And if needed - you can
  open the QtDesigner from Qt to do a more visual editing.
* Started workgin on [https://blood-lang.org/](Blood language support). Basic build, basic compilation.

## Changelog

* FreeBSD: added freeBSD packages - https://github.com/codepointerapp/codepointer/pull/255
* Editor: Preview UIC files in the IDE - https://github.com/codepointerapp/codepointer/pull/253
* Git: CommitForm.ui: make the UI shrink - https://github.com/codepointerapp/codepointer/commit/4297fd4bcab8e69d219ef921e655f76094d3d9d8
* QutepartEditor: fix LSP completion results being discarded - https://github.com/codepointerapp/codepointer/commit/825bb8d2c0547b75d8689d68f7442f2ba425c1f8
* All: monospaced font fix - https://github.com/codepointerapp/codepointer/commit/a74780752d4abe0f94bdba4a49220df37e23ac61
* Git: reset properly when removing/reverting (258) - https://github.com/codepointerapp/codepointer/commit/3a73055c5814fabe92e1de38d70c136325081922
* Git: support completion for nameless files (#257) - https://github.com/codepointerapp/codepointer/commit/df1eb1960943a17e93b621695c32041a3a79c14e
* Git: allow UI to shtink more - https://github.com/codepointerapp/codepointer/commit/361de8be32426032a52c8db7e348ce14173c4d65 https://github.com/codepointerapp/codepointer/commit/890bd3c4cefe1c11619fd7cf9aea97e0fb095125
* Linux/AppImage: display AppImage icon - https://github.com/codepointerapp/codepointer/commit/420dce846bba054dd7cd8f12b403786aae21266c
* KodoTerm- Windows: fix quoting - https://github.com/diegoiast/KodoTerm/commit/33fb5170cf894e79e52d5a466eb940d0736567a3
* KodoTerm- KodoTerm: fix scrolling: https://github.com/diegoiast/KodoTerm/commit/b36e30a25063ca4d86ab8b2608cc4d97c8832c44
* LSP: when showing references - show the actual line: https://github.com/codepointerapp/codepointer/commit/98d8face92c93306ab9b377054a6dab454f73c0b
* qmdiEditor: don't update markdown https://github.com/codepointerapp/codepointer/commit/3f0c189ae3b9ae4dcd00759a29f19fe6f36c0ba3
* All: add Blood support - https://github.com/codepointerapp/codepointer/pull/269
* Windows: mica enabled on WinUI3 - https://github.com/codepointerapp/codepointer/commit/db5ec5760a9505221e773c71ee2d48adddcadc71