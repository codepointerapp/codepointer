#!/bin/sh

# Builds codepointer and packs it into a portable .tar.gz: the local
# counterpart of the FreeBSD job in .github/workflows/freebsd.yml for
# anyone building by hand on FreeBSD, Linux or macOS.
#
# The build steps (compiler, -lutil on FreeBSD, the temporary patches to
# the CPM-pinned dependencies) match freebsd.yml, and the packing itself
# is package-tarball.sh, shared with that workflow - so a local tarball
# and a CI tarball cannot quietly diverge. On macOS the packing is the
# .app bundle with macdeployqt, as in build-bundle.sh; on Linux/FreeBSD
# it is bin/+lib/+share/ with the Qt libraries deployed into lib/.
#
# Windows is deliberately not handled here: its packaging is the Inno
# Setup installer in build.yml / build.bat, not a tarball.
#
# Usage: ./build-tarball.sh [--ce|--dev] [--version <version>]
#
#   --ce / --dev   flavour, like build-bundle.sh (default: official).
#   --version V    version for the tarball/directory names; also the
#                  version CMake reports. Default: VERSION from the
#                  environment, else as in src/main.cpp (see below).

set -x
set -e

BUILD_TYPE="OFFICIAL"
NAME_SUFFIX=""
VERSION_ARG=""

while [ $# -gt 0 ]; do
    case "$1" in
        --ce)
            BUILD_TYPE="CE"
            NAME_SUFFIX="-ce"
            ;;
        --dev)
            BUILD_TYPE="DEV"
            NAME_SUFFIX="-dev"
            ;;
        --official)
            BUILD_TYPE="OFFICIAL"
            NAME_SUFFIX=""
            ;;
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
            echo "Usage: $0 [--ce|--dev] [--version <version>]"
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

APP_NAME="codepointer${NAME_SUFFIX}"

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

# A non-interactive ssh session gets the system default PATH, which can
# leave out Homebrew (macOS) or /usr/local/bin (FreeBSD), so cmake and
# qmake would both be missing on a machine that has them. Added here
# rather than left to the caller for the same reason as in
# build-bundle.sh: interactive shells do not have this problem.
for extra in /opt/homebrew/bin /usr/local/bin; do
    if [ -d "$extra" ]; then
        PATH="$PATH:$extra"
    fi
done
export PATH

# Qt is not in one fixed place: the online installer puts it under ~/Qt
# (or ~/qt), Homebrew somewhere else again, the OS packages in the system
# paths. FreeBSD's qt6 packages need no help at all, so - like the
# workflow - QTDIR discovery is only attempted where it can be needed,
# and a QTDIR already in the environment always wins.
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

case "$OS" in
macos)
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

    if [ -z "${QTDIR:-}" ]; then
        if command -v brew >/dev/null 2>&1; then
            QTDIR=$(brew --prefix qt 2>/dev/null || true)
        fi
        if [ -z "${QTDIR:-}" ] || [ ! -d "${QTDIR:-}/bin" ]; then
            find_qt_from_home "${HOME}"/Qt/*/macos "${HOME}"/qt/*/macos || true
        fi
    fi
    if [ -z "${QTDIR:-}" ] || [ ! -x "${QTDIR:-}/bin/macdeployqt" ]; then
        echo "Could not find Qt (with macdeployqt) on macOS." >&2
        echo "Set QTDIR to your Qt installation, e.g. QTDIR=\$HOME/Qt/6.10.3/macos $0" >&2
        exit 1
    fi
    if ! command -v rsvg-convert >/dev/null 2>&1; then
        echo "NOTE: rsvg-convert not found; the icon will come from the SVG via qlmanage." >&2
    fi
    ;;
linux)
    if [ -z "${QTDIR:-}" ]; then
        find_qt_from_home "${HOME}"/Qt/*/gcc_64 "${HOME}"/qt/*/gcc_64 || true
    fi
    # With no QTDIR the system Qt is used (qmake6/qmake on PATH, as on
    # Ubuntu) - find_qt_from_home not matching is not an error here.
    ;;
freebsd)
    # Qt comes from FreeBSD's packages (see freebsd.yml); nothing to find.
    ;;
esac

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

set -- -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DBUILD_VERSION=${BUILD_TYPE} \
    -DCODEPOINTER_VERSION="$VERSION"
if command -v ninja >/dev/null 2>&1; then
    set -- "$@" -G Ninja
fi
if [ -n "${QTDIR:-}" ]; then
    set -- "$@" -DCMAKE_PREFIX_PATH="$QTDIR"
fi

case "$OS" in
freebsd)
    # cc/c++ is the base-system Clang - the compiler FreeBSD ports
    # build with. -lutil is for forkpty() in KodoTerm: it moves into
    # KodoTerm's own CMakeLists with its <libutil.h> fix (see the patches
    # below), at which point this flag becomes a harmless no-op kept
    # here until the pinned KodoTerm in the top-level CMakeLists.txt
    # moves past that fix.
    set -- "$@" -DCMAKE_C_COMPILER="${CC:-cc}" -DCMAKE_CXX_COMPILER="${CXX:-c++}" \
        -DCMAKE_EXE_LINKER_FLAGS=-lutil \
        -DCMAKE_SHARED_LINKER_FLAGS=-lutil \
        -DCMAKE_MODULE_LINKER_FLAGS=-lutil
    ;;
linux|macos)
    # Respect CC/CXX from the environment; CMake's defaults are right
    # on both (the CI compiler matrix lives in build.yml).
    if [ -n "${CC:-}" ]; then
        set -- "$@" -DCMAKE_C_COMPILER="$CC"
    fi
    if [ -n "${CXX:-}" ]; then
        set -- "$@" -DCMAKE_CXX_COMPILER="$CXX"
    fi
    ;;
esac

cmake "$@"

if [ "$OS" = "freebsd" ]; then
    # Temporary FreeBSD patches for the pinned dependencies, applied
    # between configure and build exactly as in freebsd.yml: CPM
    # downloads them during the configure above, so they can only be
    # patched now. Delete each patch once the pin in CMakeLists.txt
    # moves past the upstream fix:
    #
    #   * KodoTerm includes <util.h> on FreeBSD, where forkpty() is
    #     declared in <libutil.h> (macOS has <util.h>, FreeBSD does not).
    #   * lsp-framework only enables its (portable, plain POSIX) process/
    #     socket code for __APPLE__/__linux__/__HAIKU__, which would
    #     leave lsp::Process undefined here.
    #
    # Both are guarded on the broken pattern still being present, so a
    # pin that already carries the fix is left alone - the patches are
    # idempotent, and this script keeps working before and after the
    # pins move. sed goes through a temp file because `sed -i` means
    # different things on FreeBSD ("-i ''") and GNU/Linux/macOS.
    # The pinned dependencies live in the build tree (CPM, above).
    KODOTERM_DIR="$BUILD_DIR/_deps/kodoterm-src"
    LSP_DIR="$BUILD_DIR/_deps/lsp-framework-src"

    patch_file() {
        # $1 = file, $2 = sed script. Goes through a temp file; see above.
        _tmp=$(mktemp "${TMPDIR:-/tmp}/codepointer-sed.XXXXXX")
        sed "$2" "$1" > "$_tmp"
        cat "$_tmp" > "$1"
        rm -f "$_tmp"
    }

    if [ -f "$KODOTERM_DIR/src/PtyProcess_unix.cpp" ] && \
        grep -q 'defined(__APPLE__) || defined(__FreeBSD__)' "$KODOTERM_DIR/src/PtyProcess_unix.cpp"; then
        echo "FreeBSD patch: KodoTerm <util.h> -> <libutil.h> ($KODOTERM_DIR)" >&2
        patch_file "$KODOTERM_DIR/src/PtyProcess_unix.cpp" \
            's|#include <util.h>|#include <libutil.h>|'
    fi
    for _hdr in "$LSP_DIR/lsp/process.h" "$LSP_DIR/lsp/io/socket.h"; do
        if [ -f "$_hdr" ] && grep -q 'defined(__HAIKU__)' "$_hdr" && \
            ! grep -q 'defined(__FreeBSD__)' "$_hdr"; then
            echo "FreeBSD patch: lsp-framework POSIX guard ($_hdr)" >&2
            patch_file "$_hdr" \
                's/defined(__HAIKU__)/defined(__HAIKU__) || defined(__FreeBSD__)/'
        fi
    done
fi

cmake --build "$BUILD_DIR" --parallel

INSTALL_PREFIX="$BUILD_DIR/install"
cmake --install "$BUILD_DIR" --prefix "$INSTALL_PREFIX"

APP_NAME="$APP_NAME" ./package-tarball.sh "$INSTALL_PREFIX" "$VERSION" "$ARCHIVE"

set +x
echo "Created $ARCHIVE"
