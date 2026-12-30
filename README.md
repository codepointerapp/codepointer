# CodePointer (Blood port)

CodePointer rebuilt in Blood, with the `ui` package of Blood as its toolkit. It follows
`docs/redesign-architecture.md` in the codepointer repo: Stages 0, A, B, E, F, G and J, and a part of C.

## Build

Needs Blood 0.0.28 and wgpu-native. `BLOOD_CC` names a C compiler that finds wgpu-native.

    export BLOOD_CC=~/.local/wgpu-native/wgpu-clang
    blood build codepointer.main --dev -o build/codepointer-dev
    blood test app

Run it with files or a folder: `build/codepointer-dev FOLDER FILE...`. A folder opens as a project.
The data folder is `~/.codepointer-dev/` (settings.ini and backups/).

Pictures without a screen, of a window in a given state (see the steps in `app/shot.blood`):

    blood build codepointer.shot.main --dev -o build/shot
    build/shot FOLDER "md find" --headless-render out.png --frames 4

## Packages

A push to `codepointer-blood` builds an AppImage, a Windows installer and a macOS disk image on GitHub
(`.github/workflows/build.yml`). They are the artifacts of the run. The scripts are in `packaging/`.
On Linux, `packaging/linux/wgpu.sh FOLDER` gets wgpu-native, and `packaging/linux/appimage.sh PROGRAM OUTPUT`
makes the AppImage. Nothing is signed with a certificate, so Windows and macOS warn at the first start.

## Parts

- `app/`: everything of the app. One rule holds it together: `app.blood` is the state, `update.blood`
  changes it, `draw.blood` only draws it, and `host.blood` runs the programs.
- `vendor/`: copies of Blood's own packages `ui`, `vt` and those they need (MIT). Two of their
  test files are not loaded, because they need packages that are not here.

## Limits

- The toolkit has no dialogs for files on Linux, so the app has its own.
- No fallback fonts: Chinese, for example, shows as boxes. No input method on Wayland.
- No slanted letters: they are told by the colour in the Markdown page.
- Tried on Linux only.
