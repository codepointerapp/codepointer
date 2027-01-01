#!/usr/bin/env bash
# Installs wgpu-native, which draws the window on Linux, into /usr/local, with the C compiler that finds it. Uses sudo
# when it is not run by root.
#
# It has to be a folder of the system: the toolkit is a package from outside, and Blood lets the C files of those include
# only their own headers and those of the system.
#
# Usage: wgpu.sh [clang]     then build with BLOOD_CC=/usr/local/bin/wgpu-clang
set -euo pipefail

version=v29.0.1.1
sha256=95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a
prefix=/usr/local
clang=${1:-clang}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
root=()
[[ $(id -u) == 0 ]] || root=(sudo)

curl -fsSL --retry 3 -o "$work/wgpu.zip" \
    "https://github.com/gfx-rs/wgpu-native/releases/download/$version/wgpu-linux-x86_64-release.zip"
echo "$sha256  $work/wgpu.zip" | sha256sum --check --quiet
unzip -q "$work/wgpu.zip" -d "$work"

# Blood clears the search paths of the C compiler, so they have to be in the compiler itself.
cat > "$work/wgpu-clang" <<EOF
#!/bin/sh
exec $clang -DUI_LINUX_HAS_WGPU=1 -I$prefix/include -L$prefix/lib -Wl,-rpath,$prefix/lib "\$@"
EOF

"${root[@]}" install -Dm644 -t "$prefix/include/webgpu" "$work"/include/webgpu/*.h
"${root[@]}" install -Dm755 -t "$prefix/lib" "$work/lib/libwgpu_native.so"
"${root[@]}" install -Dm755 -t "$prefix/bin" "$work/wgpu-clang"
"${root[@]}" ldconfig
