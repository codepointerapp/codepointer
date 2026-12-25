#!/bin/sh

# Builds codepointer and packs it into a portable .tar.gz: the local
# counterpart of the FreeBSD job in .github/workflows/freebsd.yml for
# anyone building by hand on FreeBSD, Linux or macOS.
#
# The build steps match freebsd.yml (the -lutil default lives in the
# top-level CMakeLists.txt now, shared by both), and the packing itself
# is package-tarball.sh, shared with that workflow - so a local tarball
# and a CI tarball cannot quietly diverge. On macOS the packing is the
# .app bundle with macdeployqt, as in build-bundle.sh; on Linux/FreeBSD
# it is bin/+lib/+share/ with the Qt libraries deployed into lib/.
#
# Windows is deliberately not handled here: its packaging is the Inno
# Setup installer in build.yml / build.bat, not a tarball.
#
# Always builds the OFFICIAL flavour (hardcoded below - for the
# bundle flavours use build-bundle.sh / build.bat).
#
# Usage: ./build-tarball.sh [--version <version>]
#
#   --version V    version for the tarball/directory names; also the
#                  version CMake reports. Default: VERSION from the
#                  environment, else as in src/main.cpp (see below).

set -x
set -e

# Always OFFICIAL - no flavour selection in this script.
BUILD_TYPE="OFFICIAL"
VERSION_ARG=""

while [ $# -gt 0 ]; do
    case "$1" in
        --version)
            shift
            if [ $# -eq 0 ]; then
                echo "--version needs a value" >&2
                exit 1
            fi
            VERSION_ARG=$1
            ;;
        --version=*)
            VERSION_ARG=${1#--version=}
            ;;
        -h|--help)
            echo "Usage: $0 [--version <version>]"
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 1
            ;;
    esac
    shift
done

# Everything below is relative to the repo root, wherever the caller ran
# the script from.
case $0 in
    */*) _self=$0 ;;
    *) _self=$(command -v "$0" 2>/dev/null || printf '%s' "$0") ;;
esac
cd "$(dirname "$_self")"

APP_NAME="codepointer"

# Same source of truth cmake reads, rather than a second hardcoded copy:
# read at run time so bumping the version does not mean touching this
# file. An explicit --version (or $VERSION) outranks it, as a release
# tag outranks it in CI.
APP_VERSION=$(sed -n 's/.*setApplicationVersion("\([^"]*\)").*/\1/p' src/main.cpp)
VERSION=${VERSION_ARG:-${VERSION:-$APP_VERSION}}
if [ -z "${VERSION}" ]; then
    echo "Could not read the version from setApplicationVersion() in src/main.cpp" >&2
    echo "Pass one explicitly: $0 --version <version>" >&2
    exit 1
fi

# The OS name as the tarball suffix uses it, and the build directory.
# The FreeBSD suffix is freebsd15, matching the CI tarball built on
# FreeBSD 15 (the script's internal OS value stays "freebsd" for the
# build-logic branches below). The build directory is fixed per OS
# (like build-bundle.sh's macos/) rather than configurable: the script
# deletes it before configuring, and a caller-supplied path would make
# that rm -fr a footgun. uname says amd64/arm64 on BSDs; the archive
# suffixes use the same names as the other release assets
# (x86_64/aarch64).
case $(uname -s) in
    FreeBSD) OS=freebsd; ARCHIVE_OS=freebsd15; BUILD_DIR_NAME=freebsd ;;
    Linux)   OS=linux;   ARCHIVE_OS=linux;     BUILD_DIR_NAME=linux ;;
    Darwin)  OS=macos;   ARCHIVE_OS=macos;     BUILD_DIR_NAME=macos ;;
    *)
        echo "build-tarball.sh supports FreeBSD, Linux and macOS only (uname: $(uname -s))." >&2
        echo "For Windows use build.bat (the Inno Setup installer in build.yml)." >&2
        exit 1
        ;;
esac
case $(uname -m) in
    amd64) ARCH=x86_64 ;;
    arm64) ARCH=aarch64 ;;
    *)     ARCH=$(uname -m) ;;
esac
BUILD_DIR="build/${BUILD_DIR_NAME}"
ARCHIVE="dist/${APP_NAME}-${VERSION}-${ARCHIVE_OS}-${ARCH}.tar.gz"

# Qt is not in one fixed place: the online installer puts it under ~/Qt
# (or ~/qt), Homebrew somewhere else again, the OS packages in the system
# paths. A QTDIR already in the environment always wins; discovery below
# is attempted on every OS (brew exists on Linux too, and the home
# search is a harmless no-match where the OS packages provide Qt).
find_qt_from_home() {
    # $1..: globs for a Qt tree (its bin/qmake must exist to count).
    for _cand in "$@"; do
        if [ -x "${_cand}/bin/qmake" ]; then
            QTDIR=$_cand
            return 0
        fi
    done
    return 1
}

if [ "$OS" = "macos" ]; then
    # Pick an SDK the linker can actually parse, rather than trusting
    # the toolchain's own default - see the longer version of this
    # comment in build-bundle.sh. An explicit SDKROOT still wins.
    sdk_is_usable() {
        [ -n "$1" ] && [ -f "$1/usr/lib/libSystem.tbd" ] &&
            ! grep -q "arm64e\.x1" "$1/usr/lib/libSystem.tbd"
    }
    SDKROOT="${SDKROOT:-}"
    if ! sdk_is_usable "$SDKROOT"; then
        _link_target=$(readlink /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk 2>/dev/null || true)
        if sdk_is_usable "/Library/Developer/CommandLineTools/SDKs/${_link_target}"; then
            SDKROOT="/Library/Developer/CommandLineTools/SDKs/${_link_target}"
        elif sdk_is_usable "$(xcrun --show-sdk-path 2>/dev/null || true)"; then
            SDKROOT=$(xcrun --show-sdk-path)
        else
            for candidate in /Library/Developer/CommandLineTools/SDKs/MacOSX*.sdk; do
                if sdk_is_usable "$candidate"; then
                    SDKROOT="$candidate"
                    break
                fi
            done
        fi
    fi
    if [ -n "$SDKROOT" ]; then
        export SDKROOT
        echo "SDK: ${SDKROOT}" >&2
    fi

    if ! command -v rsvg-convert >/dev/null 2>&1; then
        echo "NOTE: rsvg-convert not found; the icon will come from the SVG via qlmanage." >&2
    fi
fi

# A non-interactive ssh session gets the system default PATH, which can
# leave out Homebrew (/opt/homebrew/bin) or /usr/local/bin (FreeBSD), so
# cmake, brew and qmake would all be missing on a machine that has
# them. Added here, just before the Qt discovery that needs brew,
# rather than left to the caller for the same reason as in
# build-bundle.sh: interactive shells do not have this problem.
# Unconditional: PATH entries for directories that do not exist are
# silently skipped by shell command lookup, so no existence check
# is needed.
export PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"

# Some distros use ccache on differnt locations, arch vs debian/ubuntu
if [ -x /usr/lib/ccache/clang-22 ] && [ -x /usr/lib/ccache/clang++-22 ]; then
    export CC="/usr/lib/ccache/clang-22"
    export CXX="/usr/lib/ccache/clang++-22"
elif [ -x /usr/lib/ccache/bin/clang ] && [ -x /usr/lib/ccache/bin/clang++ ]; then
    export CC="/usr/lib/ccache/bin/clang"
    export CXX="/usr/lib/ccache/bin/clang++"
elif command -v clang >/dev/null 2>&1 && command -v clang++ >/dev/null 2>&1; then
    export CC="$(command -v clang)"
    export CXX="$(command -v clang++)"
else
    echo "WARNING: No usable clang found!" >&2
fi

if [ -z "${QTDIR:-}" ]; then
    if command -v brew >/dev/null 2>&1; then
        QTDIR=$(brew --prefix qt 2>/dev/null || true)
    fi
    if [ -z "${QTDIR:-}" ] || [ ! -d "${QTDIR:-}/bin" ]; then
        find_qt_from_home "${HOME}"/Qt/*/macos "${HOME}"/qt/*/macos \
            "${HOME}"/Qt/*/gcc_64 "${HOME}"/qt/*/gcc_64 || true
    fi
fi

if [ "$OS" = "macos" ]; then
    if [ -z "${QTDIR:-}" ] || [ ! -x "${QTDIR:-}/bin/macdeployqt" ]; then
        echo "Could not find Qt (with macdeployqt) on macOS." >&2
        echo "Set QTDIR to your Qt installation, e.g. QTDIR=\$HOME/Qt/6.10.3/macos $0" >&2
        exit 1
    fi
fi

# With no QTDIR on Linux/FreeBSD the system Qt is used (qmake6/qmake
# on PATH, as on Ubuntu; FreeBSD's qt6 packages) - discovery finding
# nothing is not an error there.
if [ -n "${QTDIR:-}" ] && [ -d "${QTDIR:-}/bin" ]; then
    export QTDIR
    PATH="${QTDIR}/bin:${PATH}"
    export PATH
fi

if ! command -v cmake >/dev/null 2>&1; then
    echo "Could not find cmake in PATH." >&2
    echo "PATH is $PATH" >&2
    exit 1
fi

rm -fr "$BUILD_DIR"
mkdir -p dist

# Optional extras for the cmake invocation below, collected in "$@"
# so paths with spaces survive quoting. No compiler flags here: CMake
# picks CC/CXX from the environment itself on a fresh configure (this
# script always rm -fr's the build dir first) and otherwise finds the
# system compiler (cc/c++ on FreeBSD) unaided; only -lutil is FreeBSD
# specific, and CMakeLists.txt adds it (see there).
if [ -n "${QTDIR:-}" ]; then
    set -- "$@" -DCMAKE_PREFIX_PATH="$QTDIR"
fi

# The dependencies come from Conan when it is installed. Otherwise they are built
# from lib/.
USE_CONAN="no"
if command -v conan >/dev/null 2>&1; then
    USE_CONAN="yes"
fi

if [ "$USE_CONAN" = "yes" ]; then
    ./conan-create-all.sh -s build_type=Release
else
    # Do not modify the checkouts of someone working on these libraries
    if [ ! -d lib/qmdilib ] || [ ! -d lib/qutepart-cpp ]; then
        sh ./get-code.sh
    fi
    set -- "$@" -DCODEPOINTER_WORK_OFFLINE=ON
fi

INSTALL_PREFIX="$BUILD_DIR/install"
cmake -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DBUILD_VERSION="${BUILD_TYPE}" -DCODEPOINTER_VERSION="$VERSION" "$@"
cmake --build "$BUILD_DIR" --config Release
cmake --install "$BUILD_DIR" --prefix "$INSTALL_PREFIX"

# An offline build does not download nor install the icons
if [ "$USE_CONAN" = "no" ]; then
    icons_script="$PWD/cmake/download-icons.cmake"
    (cd "$BUILD_DIR" && cmake -P "$icons_script")
    icons_dest="$INSTALL_PREFIX/share"
    for app in "$INSTALL_PREFIX"/*.app; do
        if [ -d "$app" ]; then
            icons_dest="$app/Contents/share"
        fi
    done
    mkdir -p "$icons_dest"
    cp -R "$BUILD_DIR/share/icons" "$icons_dest/"
fi

APP_NAME="$APP_NAME" ./package-tarball.sh "$INSTALL_PREFIX" "$VERSION" "$ARCHIVE"

set +x
echo "Created $ARCHIVE"
