#!/usr/bin/env bash
# Starts an AppImage on a display of its own, and fails when it does not stay open.
#
# Usage: smoke.sh <file.AppImage>     needs xvfb and mesa-vulkan-drivers
set -euo pipefail

home=$(mktemp -d)
trap 'rm -rf "$home"' EXIT
code=0
env -u WAYLAND_DISPLAY HOME="$home" APPIMAGE_EXTRACT_AND_RUN=1 \
    xvfb-run -a -s "-screen 0 1280x800x24" timeout 15 "$(realpath "$1")" || code=$?
# 124: it was still open when the time was over.
if [ "$code" != 124 ]; then
    echo "The app ended with $code" >&2
    exit 1
fi
