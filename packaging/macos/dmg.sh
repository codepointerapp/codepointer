#!/usr/bin/env bash
# Makes the app bundle of a program that is built, and a disk image to install it from.
#
# Usage: dmg.sh <program> <version> <output.dmg>
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
program=$1
version=$2
output=$3
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

app="$work/image/CodePointer Blood.app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources" "$(dirname "$output")"
install -m 755 "$program" "$app/Contents/MacOS/codepointer-blood"
install -m 644 "$here/../../scintilla/lib/License.txt" "$app/Contents/Resources/Scintilla-License.txt"
install -m 644 "$here/../../litehtml/lib/License.txt" "$app/Contents/Resources/litehtml-License.txt"
sed "s/@VERSION@/$version/" "$here/Info.plist" > "$app/Contents/Info.plist"
plutil -lint "$app/Contents/Info.plist"
bash "$here/make-icns.sh" "$here/../codepointer-blood.svg" "$here/../../flavors/ce/codepointer-ce.ico" \
    "$app/Contents/Resources/codepointer-blood.icns"

# There is no Apple certificate, so this is an ad-hoc signature. Without any, an Apple silicon Mac
# does not run the program at all.
codesign --force --sign - "$app"
codesign --verify --strict "$app"

# The user drags the app over this link to install it.
ln -s /Applications "$work/image/Applications"
hdiutil create -volname "CodePointer Blood" -srcfolder "$work/image" -fs HFS+ -format UDZO -ov "$output"
