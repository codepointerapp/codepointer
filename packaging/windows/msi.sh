#!/usr/bin/env bash
# Makes the installer: packaging/windows/msi.sh FOLDER VERSION NUMBER OUTPUT
# The folder has codepointer-blood.exe and the three libraries of Visual C++. The number is that of Windows, such as 0.1.0.
# It needs WiX 5 and its dialogs:
#   dotnet tool install --global wix --version 5.0.2
#   wix extension add --global WixToolset.UI.wixext/5.0.2
set -euo pipefail

folder=$(cygpath -aw "$1")
version=$2
number=$3
output=$(cygpath -aw "$4")
cd "$(dirname "$0")/../.."
wix build packaging/windows/codepointer-blood.wxs -arch x64 -ext WixToolset.UI.wixext -pdbtype none \
    -d "Build=$folder" -d "Version=$version" -d "Number=$number" -o "$output"
