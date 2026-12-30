#!/usr/bin/env bash
# Puts wgpu-native, which draws the window on Linux, in a folder, with the C compiler that finds it.
#
# Usage: wgpu.sh <folder> [clang]     then build with BLOOD_CC=<folder>/wgpu-clang
set -euo pipefail

version=v29.0.1.1
sha256=95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a
mkdir -p "$1"
prefix=$(cd "$1" && pwd)
clang=${2:-clang}

curl -fsSL --retry 3 -o "$prefix/wgpu.zip" \
    "https://github.com/gfx-rs/wgpu-native/releases/download/$version/wgpu-linux-x86_64-release.zip"
echo "$sha256  $prefix/wgpu.zip" | sha256sum --check --quiet
unzip -qo "$prefix/wgpu.zip" -d "$prefix"
rm "$prefix/wgpu.zip"

# Blood clears the search paths of the C compiler, so they have to be in the compiler itself.
cat > "$prefix/wgpu-clang" <<EOF
#!/bin/sh
exec $clang -DUI_LINUX_HAS_WGPU=1 -I"$prefix/include" -L"$prefix/lib" -Wl,-rpath,"$prefix/lib" "\$@"
EOF
chmod +x "$prefix/wgpu-clang"
