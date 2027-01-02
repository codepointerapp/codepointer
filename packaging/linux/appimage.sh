#!/usr/bin/env bash
# Makes an AppImage of a program that is built.
#
# Usage: appimage.sh <program> <output.AppImage>
set -euo pipefail

version=1-alpha-20251107-1
here=$(cd "$(dirname "$0")" && pwd)
program=$(realpath "$1")
output=$(realpath -m "$2")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

curl -fsSL --retry 3 -o "$work/linuxdeploy" \
    "https://github.com/linuxdeploy/linuxdeploy/releases/download/$version/linuxdeploy-x86_64.AppImage"
echo "c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d  $work/linuxdeploy" | sha256sum --check --quiet
chmod +x "$work/linuxdeploy"

install -Dm755 "$program" "$work/AppDir/usr/bin/codepointer-blood"
install -Dm644 "$here/../../scintilla/lib/License.txt" "$work/AppDir/usr/share/doc/codepointer-blood/Scintilla-License.txt"
install -Dm644 "$here/../../litehtml/lib/License.txt" "$work/AppDir/usr/share/doc/codepointer-blood/litehtml-License.txt"
mkdir -p "$(dirname "$output")"
cd "$work"
# Runs without FUSE, which build machines and containers do not have.
export APPIMAGE_EXTRACT_AND_RUN=1
LDAI_OUTPUT="$output" ./linuxdeploy --appdir AppDir \
    --desktop-file "$here/codepointer-blood.desktop" \
    --icon-file "$here/../codepointer-blood.svg" \
    --output appimage

# The machine that builds has the library too, so a start there would not tell that it is missing.
if ! compgen -G "AppDir/usr/lib*/libwgpu_native.so*" > /dev/null; then
    echo "libwgpu_native.so is not in the AppImage" >&2
    rm -f "$output"
    exit 1
fi
