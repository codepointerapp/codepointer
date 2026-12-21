#!/bin/sh
# Packs an already-installed tree into a portable .tar.gz.
#
# This is the packing half of the FreeBSD job in .github/workflows/freebsd.yml,
# extracted so it does not live as a block of inline YAML, and generalised:
# the same steps run on FreeBSD, Linux (ELF) and macOS. build-tarball.sh does
# the build and then calls this; freebsd.yml calls it after its own build.
#
# Usage: ./package-tarball.sh <install-prefix> <version> <archive>
#
#   <install-prefix>  a `cmake --install --prefix` tree: bin/, lib/, share/
#                     on ELF, a .app bundle at its root on macOS.
#   <version>         used for the top-level directory name
#                     (codepointer-<version>/).
#   <archive>         the .tar.gz to create.
#
# Environment:
#   APP_NAME      binary/bundle base name (default: codepointer).
#   QTDIR         the Qt tree the binary was built against, if any. Its
#                 qmake/macdeployqt is preferred; the libraries and plugins
#                 bundled below are the ones that Qt reports, so a qmake
#                 from a different Qt would bundle the wrong libraries.
#   QMAKE         explicit qmake path (overrides QTDIR).
#   QTDEPLOYQT    explicit qtdeployqt path (overrides lookup, ELF only).
#   MACDEPLOYQT   explicit macdeployqt path (overrides QTDIR, macOS only).
#
# What ends up in the tarball, on ELF:
#   codepointer-<version>/bin/codepointer (+ qt.conf)
#   codepointer-<version>/lib/...             (Qt libraries, deployed below)
#   codepointer-<version>/lib/qt6/plugins/...
#   codepointer-<version>/share/...
#   codepointer-<version>/codepointer.sh      (launcher, sets LD_LIBRARY_PATH)
#   codepointer-<version>/README.md, LICENSE
# On macOS the .app bundle replaces bin/+lib/ (macdeployqt copies the Qt
# frameworks into it), with the same launcher, docs and top-level directory.

set -eu

if [ $# -ne 3 ]; then
    echo "Usage: $0 <install-prefix> <version> <archive>" >&2
    exit 2
fi

PREFIX_DIR=$1
VERSION=$2
ARCHIVE=$3
APP_NAME=${APP_NAME:-codepointer}

case $(uname -s) in
    Darwin)           OS=macos ;;
    FreeBSD|*BSD|DragonFly) OS=elf; IS_BSD=yes ;;
    Linux)            OS=elf ;;
    *)
        echo "package-tarball.sh supports ELF (FreeBSD/Linux/BSD) and macOS;" >&2
        echo "for Windows packaging see build.yml / build.bat." >&2
        exit 1
        ;;
esac

if [ ! -d "$PREFIX_DIR" ]; then
    echo "Install prefix $PREFIX_DIR does not exist (did cmake --install run?)" >&2
    exit 1
fi

# The docs travel with the tarball. Take them from the current directory when
# run from the repo root (both callers do), else from next to this script.
SCRIPT_DIR=$(CDPATH= cd "$(dirname "$0")" && pwd)
copy_docs() {
    for _doc in README.md LICENSE; do
        if [ -f "$_doc" ]; then
            cp "$_doc" "$1/"
        elif [ -f "$SCRIPT_DIR/$_doc" ]; then
            cp "$SCRIPT_DIR/$_doc" "$1/"
        fi
    done
}

# --- ELF deploy helpers -------------------------------------------------
# qtdeploy: bundle the Qt libraries/plugins the executable needs
# into $TOP/lib. This is the ELF counterpart of macdeployqt (macOS
# branch above): there is no qtdeployqt for ELF/FreeBSD - see the
# ELF section comment for why the steps are hand-rolled here.
qtdeploy_fallback() {
    QT_LIBS_DIR=$("$QMAKE_BIN" -query QT_INSTALL_LIBS)
    QT_PLUGINS_SRC=$("$QMAKE_BIN" -query QT_INSTALL_PLUGINS)
    QT_PREFIX_DIR=$("$QMAKE_BIN" -query QT_INSTALL_PREFIX)
    echo "Bundling Qt libraries from ${QT_LIBS_DIR}"

    QT_PLUGINS="$TOP/lib/qt6/plugins"
    mkdir -p "$TOP/lib" "$QT_PLUGINS"
    # Only the plugins the app can load, not the whole Qt plugin tree: no
    # SQL drivers, designer, QML tooling, printing, or the non-xcb/wayland
    # platforms (eglfs, linuxfb, vnc, offscreen, ...). Keep this list in
    # step with what the app uses (Svg icons, OpenSSL for HTTPS, xcb or
    # wayland as the window system).
    QT_PLUGIN_KEEP="platforms/libqxcb.so platforms/libqwayland.so
        platforminputcontexts platformthemes iconengines imageformats
        tls/libqopensslbackend.so xcbglintegrations
        wayland-decoration-client wayland-graphics-integration-client
        wayland-shell-integration"
    if [ -d "$QT_PLUGINS_SRC" ]; then
        for _entry in $QT_PLUGIN_KEEP; do
            # A plugin Qt does not ship on this system is skipped, not an error.
            if [ -e "$QT_PLUGINS_SRC/$_entry" ]; then
                _parent=$(dirname "$_entry")
                mkdir -p "$QT_PLUGINS/$_parent"
                cp -R -P "$QT_PLUGINS_SRC/$_entry" "$QT_PLUGINS/$_parent/"
            fi
        done
        # Plain -R -P, not -a: on BSDs -a/-p also preserves file
        # flags, ACLs and ownership, and base libraries carry the
        # schg flag (e.g. /lib/libcrypt.so.5) - an schg copy cannot
        # be opened for writing, chmodded or removed, even by its
        # owner. patchelf rewrites these copies in place below, so
        # they also need owner-write permission (cp keeps the
        # source mode masked by umask, e.g. 444 -> 444).
        chmod -R u+w "$QT_PLUGINS"
    fi

    # Breadth-first over the executable, every plugin and every
    # library copied so far: a copied library brings its own
    # dependencies, which are not visible from the executable alone.
    # POSIX sh has no arrays, so the queue is a file and LINE is the
    # read index into it; a library is queued when it is copied.
    #
    # ldd runs with the not-yet-bundled Qt lib directory (and the
    # already-bundled lib/) on LD_LIBRARY_PATH. Without it, a plugin
    # copied out of the Qt tree resolves its libraries through the
    # RUNPATH it was installed with ($ORIGIN/../../lib pointing into
    # the Qt tree it just left), so on a loader without the Qt prefix
    # in its default search path - Linux with an aqtinstall Qt -
    # every library only a plugin needs would report "not found"
    # and never be copied. FreeBSD did not notice: its ld.so finds
    # /usr/local/lib by default.
    #
    # A dependency that is still unresolved after that is fatal for
    # the executable, for a bundled library and for a platform
    # plugin - the app cannot start without them. For any other
    # plugin it is not: a full Qt installation ships plugins whose
    # client libraries exist nowhere on the packing machine (the
    # Oracle/MySQL SQL drivers), and the app never loads those. Such
    # a plugin cannot load anywhere either, so it is dropped from
    # the tarball with a warning instead of failing the whole pack.
    DEPLOY_WORK="$WORK/qtdeploy"
    mkdir -p "$DEPLOY_WORK"
    QUEUE="$DEPLOY_WORK/queue"
    DONE="$DEPLOY_WORK/done"
    MISSING="$DEPLOY_WORK/missing"
    DROPPED="$DEPLOY_WORK/dropped"
    printf '%s\n' "$TOP/bin/$APP_NAME" > "$QUEUE"
    find "$QT_PLUGINS" -name '*.so' >> "$QUEUE"
    : > "$DONE"
    : > "$MISSING"
    : > "$DROPPED"
    DEPLOY_LD_LIBRARY_PATH="$TOP/lib:$QT_LIBS_DIR"
    if [ -n "${QT_PREFIX_DIR:-}" ]; then
        DEPLOY_LD_LIBRARY_PATH="$DEPLOY_LD_LIBRARY_PATH:$QT_PREFIX_DIR/lib"
    fi
    if [ -n "${LD_LIBRARY_PATH:-}" ]; then
        DEPLOY_LD_LIBRARY_PATH="$DEPLOY_LD_LIBRARY_PATH:$LD_LIBRARY_PATH"
    fi
    LINE=0
    while [ "$LINE" -lt "$(wc -l < "$QUEUE" | tr -d ' ')" ]; do
        LINE=$((LINE + 1))
        CURRENT=$(sed -n "${LINE}p" "$QUEUE")
        [ -n "$CURRENT" ] || continue
        grep -qxF "$CURRENT" "$DONE" && continue
        printf '%s\n' "$CURRENT" >> "$DONE"
        case "$CURRENT" in
            "$TOP"/lib/qt6/plugins/platforms/*) REQUIRED=yes ;;
            "$TOP"/lib/qt6/plugins/*)           REQUIRED=no ;;
            *)                                   REQUIRED=yes ;;
        esac
        LD_LIBRARY_PATH="$DEPLOY_LD_LIBRARY_PATH" \
            ldd "$CURRENT" > "$DEPLOY_WORK/ldd.out" 2>/dev/null || true
        while IFS= read -r ENTRY; do
            case "$ENTRY" in
                *" => not found"*)
                    if [ "$REQUIRED" = "yes" ]; then
                        printf '%s\n' "unresolved dependency: $ENTRY (needed by $CURRENT)" >> "$MISSING"
                    else
                        printf '%s\n' "$CURRENT" >> "$DROPPED"
                        printf '%s\n' "NOTE: dropping plugin with unresolved dependency: $ENTRY (needed by $CURRENT)" >&2
                    fi
                    ;;
                *" => "*)
                    DEP=${ENTRY#* => }
                    DEP=${DEP%% *}
                    case $(basename "$DEP") in
                        # Base-system libraries that must never be
                        # bundled: the tarball is only portable while
                        # it still uses the target's loader and C
                        # runtime. This covers the ones that live in
                        # the same directory as a system Qt
                        # (/usr/lib/<triplet> on multiarch Linux) and,
                        # on the BSDs, the loader in /lib (libthr.so.*).
                        # The C++ runtime trio (libc++/libc++abi/
                        # libunwind) is handled in the * branch below:
                        # bundled on BSDs, left to the target on Linux.
                        libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|\
                        libthr.so.*|librt.so.*|libresolv.so.*|libanl.so.*|\
                        libnss_*|libutil.so.*|libgcc_s.so.*|\
                        libstdc++.so.*|ld-linux*|ld-*.so.*)
                            ;;
                        *)
                            DEST=""
                            case "$DEP" in
                                "$QT_LIBS_DIR"/*|"$QT_PREFIX_DIR"/lib/*)
                                    case $(basename "$DEP") in
                                        # C++ runtime: on Linux it stays
                                        # the target's (as before); on
                                        # BSDs it is bundled like any
                                        # other needed library (below).
                                        libc++.so.*|libc++abi.so.*|libunwind.so.*)
                                            if [ -n "${IS_BSD:-}" ]; then
                                                DEST="$TOP/lib/$(basename "$DEP")"
                                            fi
                                            ;;
                                        *)
                                            DEST="$TOP/lib/$(basename "$DEP")"
                                            ;;
                                    esac
                                    ;;
                            esac
                            if [ -z "$DEST" ] && [ -n "${IS_BSD:-}" ]; then
                                # BSDs: bundle base-system libraries
                                # a bundled library needs too, filed
                                # under the name the loader asked for
                                # (the DT_NEEDED in the ldd line), not
                                # the basename of wherever it resolved.
                                # QtNetwork and Qt's TLS backend link
                                # FreeBSD base OpenSSL, whose soname
                                # moved between releases
                                # (libcrypto.so.30/libssl.so.30 on 14,
                                # libcrypto.so.3/libssl.so.3 on 15+) -
                                # expecting the target to provide the
                                # same base soname breaks the tarball
                                # across releases. Filing by DT_NEEDED
                                # name needs no hardcoded path or
                                # version and keeps the ssl/crypto pair
                                # together in lib/. The same applies to
                                # the C++ runtime: libc++.so.1 (with
                                # libc++abi/libunwind following through
                                # the BFS chain) is bundled so the
                                # bundled Qt libraries and this binary
                                # see the libc++ they were built against.
                                # libc++'s internal symbols churn between
                                # point releases - std::__1::__hash_memory
                                # is exported by <=18, removed in 19 and
                                # exported again in 21 - so a build/run
                                # point-release mismatch (CI VM vs user
                                # machine) breaks otherwise-identical
                                # 15.x systems. Linux keeps the old
                                # behaviour above: system libraries stay
                                # the target's.
                                NEEDED=$(printf '%s' "$ENTRY" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*=>.*//')
                                DEST="$TOP/lib/$NEEDED"
                            fi
                            if [ -n "$DEST" ] && [ ! -e "$DEST" ]; then
                                # Plain cp, not cp -p: on BSDs -p also
                                # preserves file flags, and base
                                # libraries in /lib carry schg (e.g.
                                # libcrypt.so.5) - patchelf below
                                # cannot open an schg copy for writing
                                # ("Operation not permitted"), and
                                # neither can chmod or rm clear it.
                                # Plain cp inherits no flags, ownership
                                # or ACLs; the mode it keeps (source
                                # masked by umask) can still be
                                # read-only (444 in /lib), hence the
                                # chmod for patchelf's in-place rewrite.
                                cp "$DEP" "$DEST"
                                chmod u+w "$DEST"
                                printf '%s\n' "$DEP" >> "$QUEUE"
                            fi
                            ;;
                    esac
                    ;;
            esac
        done < "$DEPLOY_WORK/ldd.out"
    done
    if [ -s "$MISSING" ]; then
        cat "$MISSING" >&2
        exit 1
    fi
    # Drop the optional plugins collected above (deduplicated; a
    # plugin can report several missing libraries). See the comment
    # on REQUIRED in the loop.
    if [ -s "$DROPPED" ]; then
        sort -u "$DROPPED" > "$DROPPED.uniq"
        while IFS= read -r PLUGIN; do
            echo "Dropping $PLUGIN (unresolved optional dependencies, see above)" >&2
            rm -f "$PLUGIN"
        done < "$DROPPED.uniq"
    fi
    find "$TOP/lib" -maxdepth 1 -name 'libQt6Core.so*' | grep -q . || {
        echo "libQt6Core was not bundled into $TOP/lib" >&2
        echo "  qmake used: $QMAKE_BIN (QT_INSTALL_LIBS=$QT_LIBS_DIR)." >&2
        echo "  Point QTDIR/QMAKE at the Qt the binary was built against." >&2
        exit 1
    }

    printf '%s\n' '[Paths]' 'Prefix = ..' 'Libraries = lib' \
        'Plugins = lib/qt6/plugins' > "$TOP/bin/qt.conf"
}

# qtdeploy: deploy Qt libraries/plugins into $TOP/lib, preferring
# Qt's own qtdeployqt when the Qt in use ships one (looked up in
# $QTDIR/bin, next to qmake, then on PATH; $QTDEPLOYQT overrides).
# No current Qt (6.9-6.12, FreeBSD qt6-tools) ships an ELF
# qtdeployqt - only android/wasm/harmony variants - so the hand-rolled
# fallback below is what runs today; if qtdeployqt appears, it takes
# over, and this falls back again if it fails.
qtdeploy() {
    _qtdeployqt=${QTDEPLOYQT:-}
    if [ -z "$_qtdeployqt" ] && [ -n "${QTDIR:-}" ] && [ -x "${QTDIR:-}/bin/qtdeployqt" ]; then
        _qtdeployqt="${QTDIR:-}/bin/qtdeployqt"
    fi
    if [ -z "$_qtdeployqt" ] && [ -n "${QMAKE_BIN:-}" ] && [ -x "$(dirname "$QMAKE_BIN")/qtdeployqt" ]; then
        _qtdeployqt="$(dirname "$QMAKE_BIN")/qtdeployqt"
    fi
    if [ -z "$_qtdeployqt" ] && command -v qtdeployqt >/dev/null 2>&1; then
        _qtdeployqt=$(command -v qtdeployqt)
    fi
    if [ -n "$_qtdeployqt" ] && [ -x "$_qtdeployqt" ]; then
        echo "Deploying Qt libraries with $_qtdeployqt"
        if "$_qtdeployqt" "$TOP/bin/$APP_NAME" -verbose=1; then
            return 0
        fi
        echo "NOTE: $_qtdeployqt failed; falling back to the built-in deployer" >&2
    fi
    qtdeploy_fallback
}

# $ORIGIN is expanded by the loader to the directory of the object
# being loaded, so these work from any unpack location. Best effort:
# without patchelf the loader still finds the bundled libraries via
# the LD_LIBRARY_PATH in codepointer.sh, which is the fallback that
# makes a tarball packed without patchelf usable at all.
# fix_runpaths: rewrite RUNPATHs to $ORIGIN-relative paths (see below).
fix_runpaths() {
    if command -v patchelf >/dev/null 2>&1; then
        mkdir -p "$TOP/lib" "$TOP/lib/qt6/plugins"
        patchelf --set-rpath '$ORIGIN/../lib' "$TOP/bin/$APP_NAME"
        find "$TOP/lib" -maxdepth 1 -type f -name '*.so*' \
            -exec patchelf --set-rpath '$ORIGIN' {} +
        # A plugin's RUNPATH has to climb from its own directory back to
        # lib/: one level per path component below lib/ (platforms/ is
        # three below, a plugin sitting in plugins/ itself is two).
        # Counting, rather than the fixed ../../.. this used to use,
        # keeps plugins outside a category directory from pointing one
        # level too far up.
        find "$TOP/lib/qt6/plugins" -type f -name '*.so' > "$WORK/plugin-list"
        while IFS= read -r PLUGIN; do
            PLUGIN_DIR=$(dirname "$PLUGIN")
            REL_DIR=${PLUGIN_DIR#"$TOP/lib"}
            REL_DIR=${REL_DIR#/}
            _rpath='$ORIGIN'
            _rest=$REL_DIR
            while [ -n "$_rest" ]; do
                _rpath="$_rpath/.."
                case "$_rest" in
                    */*) _rest=${_rest#*/} ;;
                    *) break ;;
                esac
            done
            patchelf --set-rpath "$_rpath" "$PLUGIN"
        done < "$WORK/plugin-list"
    else
        echo "NOTE: patchelf not found; bundled libraries are found via the" >&2
        echo "      LD_LIBRARY_PATH in codepointer.sh instead of RUNPATHs." >&2
        echo "      Install patchelf (e.g. pkg install patchelf) to also make" >&2
        echo "      a direct bin/$APP_NAME invocation work." >&2
    fi
}

# Where the staged tree lives. Removed on exit, successful or not.
# The chmod is a backstop for read-only staged copies (mode 444
# base libraries on FreeBSD): without owner write permission
# patchelf cannot open its copy and rm cannot remove it.
WORK=$(mktemp -d "${TMPDIR:-/tmp}/codepointer-package.XXXXXX")
trap 'chmod -R u+w "$WORK" 2>/dev/null; rm -rf "$WORK"' 0
trap 'exit 1' INT TERM HUP

STAGE_ROOT="$WORK/stage"
TOP_NAME="${APP_NAME}-${VERSION}"
TOP="$STAGE_ROOT/$TOP_NAME"
mkdir -p "$TOP"

case "$OS" in
macos)
    # --- macOS ---------------------------------------------------------
    # The install tree is a .app bundle at its root, not bin/+lib/. Copy
    # the bundle, then let macdeployqt do the same job the ELF branch does
    # with ldd+patchelf (copy Qt frameworks/plugins in, fix install names),
    # because a Mach-O deployer written here would only be a worse copy
    # of it: Homebrew/aqtinstall Qt ships as frameworks with internal
    # rpaths that blind copying breaks.
    APP_BUNDLE=""
    for _cand in "$PREFIX_DIR/${APP_NAME}.app" "$PREFIX_DIR/${APP_NAME}"*.app; do
        if [ -d "$_cand" ]; then
            APP_BUNDLE=$_cand
            break
        fi
    done
    if [ -z "$APP_BUNDLE" ]; then
        echo "Expected a ${APP_NAME}.app bundle in $PREFIX_DIR, found:" >&2
        ls "$PREFIX_DIR" >&2
        exit 1
    fi
    APP_BASE=$(basename "$APP_BUNDLE")
    APP_EXEC=${APP_BASE%.app}
    cp -R "$APP_BUNDLE" "$TOP/"

    # Runtime data (indenters.json, lsp-servers.json) is installed to
    # <prefix>/share/, outside the bundle, while the app looks for it at
    # Contents/share/. Folding it in here keeps the tarball complete
    # instead of shipping a bundle that cannot find its settings.
    if [ -d "$PREFIX_DIR/share" ]; then
        mkdir -p "$TOP/$APP_BASE/Contents/share"
        cp -R "$PREFIX_DIR/share/." "$TOP/$APP_BASE/Contents/share/"
    fi

    copy_docs "$TOP"

    # No LD_LIBRARY_PATH/DYLD_LIBRARY_PATH here: macdeployqt records
    # @loader_path-relative rpaths in the bundle, and the apps that are
    # launched through LaunchServices lose DYLD_* environment anyway.
    printf '%s\n' \
        '#!/bin/sh' \
        '# Runs the bundled app binary, forwarding all arguments to it.' \
        'case $0 in' \
        '  */*) _self=$0 ;;' \
        '  *) _self=$(command -v "$0" 2>/dev/null || printf "%s" "$0") ;;' \
        'esac' \
        '_dir=$(CDPATH= cd "$(dirname "$_self")" && pwd)' \
        "exec \"\$_dir/$APP_BASE/Contents/MacOS/$APP_EXEC\" \"\$@\"" \
        > "$TOP/codepointer.sh"
    chmod +x "$TOP/codepointer.sh"

    DEPLOYQT=${MACDEPLOYQT:-}
    if [ -z "$DEPLOYQT" ] && [ -n "${QTDIR:-}" ] && [ -x "${QTDIR:-}/bin/macdeployqt" ]; then
        DEPLOYQT="${QTDIR:-}/bin/macdeployqt"
    fi
    if [ -z "$DEPLOYQT" ] && command -v macdeployqt >/dev/null 2>&1; then
        DEPLOYQT=$(command -v macdeployqt)
    fi
    if [ -n "$DEPLOYQT" ]; then
        "$DEPLOYQT" "$TOP/$APP_BASE" -verbose=1
    else
        echo "NOTE: macdeployqt not found; the tarball will need a system Qt." >&2
        echo "      Set QTDIR to your Qt installation so it can be bundled." >&2
    fi

    # Ad-hoc, like CI. macdeployqt already ad-hoc signs what it deploys, so
    # this signs the finished bundle (including anything folded in above)
    # and verifies it. Not notarised: that needs a Developer ID certificate.
    if command -v codesign >/dev/null 2>&1; then
        codesign --force --deep --sign - "$TOP/$APP_BASE"
        codesign --verify --deep --strict "$TOP/$APP_BASE"
    fi
    ;;

*)
    # --- ELF (FreeBSD, Linux, other BSDs) ------------------------------
    # There is no qtdeployqt for FreeBSD/Linux (macdeployqt and
    # windeployqt are macOS/Windows only), and Qt's generic CMake
    # deployment tool needs file(GET_RUNTIME_DEPENDENCIES), which CMake
    # only learned on FreeBSD in 4.4 - the pkg cmake is 3.31. So do the
    # same steps here with native tools: copy the Qt plugins in, bundle
    # every library under the Qt prefix that the executable or a plugin
    # needs (recursively, via ldd; base-system libraries are left to the
    # target machine on Linux, while on the BSDs they are bundled under
    # the name the loader asked for - see the loop below), point Qt at
    # the bundled plugins with a qt.conf, and rewrite RUNPATHs to
    # $ORIGIN-relative paths with patchelf when it is available.
    if [ ! -x "$PREFIX_DIR/bin/$APP_NAME" ]; then
        echo "Expected $PREFIX_DIR/bin/$APP_NAME, found:" >&2
        ls -R "$PREFIX_DIR" >&2
        exit 1
    fi
    cp -R "$PREFIX_DIR/." "$TOP/"
    copy_docs "$TOP"

    # Launcher at the top of the package, so the user does not have to
    # know (or type) the bin/ path. bin/ is resolved relative to this
    # script's own directory, and "$@" forwards every argument unchanged.
    #
    # LD_LIBRARY_PATH is set to the bundled lib/ (preserving any value the
    # caller already had) rather than relying on the $ORIGIN RUNPATHs
    # alone: not every loader honours them - patchelf may be unavailable
    # when the tarball was packed, and RUNPATH does not apply to the
    # transitive dependencies of dlopen()ed plugins the way RPATH does.
    # The plugins inherit this environment, so they resolve their bundled
    # libraries the same way. QT_PLUGIN_PATH is set for the same reason:
    # qt.conf below is the primary mechanism, this covers a Qt that does
    # not find it.
    printf '%s\n' \
        '#!/bin/sh' \
        '# Runs the bundled binary, forwarding all arguments to it.' \
        '# LD_LIBRARY_PATH/QT_PLUGIN_PATH point at the bundled libraries and' \
        '# plugins; any value the caller already had is preserved, appended.' \
        'case $0 in' \
        '  */*) _self=$0 ;;' \
        '  *) _self=$(command -v "$0" 2>/dev/null || printf "%s" "$0") ;;' \
        'esac' \
        '_dir=$(CDPATH= cd "$(dirname "$_self")" && pwd)' \
        'LD_LIBRARY_PATH="$_dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"' \
        'export LD_LIBRARY_PATH' \
        'QT_PLUGIN_PATH="$_dir/lib/qt6/plugins${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"' \
        'export QT_PLUGIN_PATH' \
        "exec \"\$_dir/bin/$APP_NAME\" \"\$@\"" \
        > "$TOP/codepointer.sh"
    chmod +x "$TOP/codepointer.sh"

    # --- qtdeploy ------------------------------------------------------
    # qmake lookup, in order: $QMAKE, $QTDIR/bin/qmake, then qmake6 or
    # qmake on PATH (qmake6 first: plain qmake is Qt5 on some distros,
    # and the paths queried below must be Qt6's).
    QMAKE_BIN=${QMAKE:-}
    if [ -z "$QMAKE_BIN" ] && [ -n "${QTDIR:-}" ] && [ -x "${QTDIR:-}/bin/qmake" ]; then
        QMAKE_BIN="${QTDIR:-}/bin/qmake"
    fi
    if [ -z "$QMAKE_BIN" ]; then
        QMAKE_BIN=$(command -v qmake6 || command -v qmake || true)
    fi

    if [ -z "$QMAKE_BIN" ]; then
        echo "NOTE: no qmake found; Qt libraries/plugins were not bundled," >&2
        echo "      so the tarball needs a system Qt on the target machine." >&2
        exit 1
    fi

    qtdeploy

    fix_runpaths

    # Final sanity check: with the bundled lib/ on the search path
    # (what codepointer.sh sets up at launch), the staged binary must
    # resolve every library. Fail the pack here rather than shipping
    # a tarball that dies on the user's machine - this catches deps
    # the BFS missed (dlopen'd libraries, patchelf-less RUNPATHs).
    if LD_LIBRARY_PATH="$TOP/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
        ldd "$TOP/bin/$APP_NAME" 2>/dev/null | grep -q 'not found'; then
        echo "bundled binary still has unresolved dependencies:" >&2
        LD_LIBRARY_PATH="$TOP/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
            ldd "$TOP/bin/$APP_NAME" >&2
        exit 1
    fi
    ;;
esac

# Create the archive from the staging root, so the tarball's top-level
# directory is codepointer-<version>/. The archive path is made absolute
# first: `tar -C` changes directory for the files it reads, and a
# relative -f would then land in the staging dir instead of $ARCHIVE.
# realpath on the directory (created first - BSD realpath requires
# existing components and the tarball does not exist yet) plus the
# basename; plain `realpath "$ARCHIVE"` fails on BSD for the
# not-yet-created archive, and GNU's -m flag does not exist there.
mkdir -p "$(dirname "$ARCHIVE")"
ARCHIVE="$(realpath "$(dirname "$ARCHIVE")")/$(basename "$ARCHIVE")"
tar -czf "$ARCHIVE" -C "$STAGE_ROOT" "$TOP_NAME"

echo "Created $ARCHIVE"
ls -lh "$ARCHIVE"
du -sh "$TOP"
ls "$TOP"
