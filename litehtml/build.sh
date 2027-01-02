#!/usr/bin/env bash
# Downloads litehtml, which has the HTML parser Gumbo in it, and a style for Markdown that looks like the one of
# GitHub, and builds them with the files of native/ into lib/. Like scintilla/build.sh, it has to run once before
# `blood build`, and does nothing when lib/ is up to date.
#
# Usage: build.sh             CXX and AR name the tools; clang++ and llvm-ar or ar are the defaults
#        build.sh --update    moves the versions below to the newest ones, and builds those
set -euo pipefail

# A commit, as the newest release (0.10) has no selection.
litehtml=b6392655bc550102abce1ef786fa3beffe1d4f19
litehtml_sha256=b61e0b4c1ca0920fc9654bdf970d9a8cad1b390972fa0ca8775f74d24675421f
# Written to look like GitHub, without the style sheets of GitHub. It has no releases, so this is a commit.
style=d4b52ad137a31e85a1a8dafb1c3a410412872123
style_sha256=7e45f34198553a3ab5212f902346bf12258934154daf8dc52608f6a76dd8a527

here=$(cd "$(dirname "$0")" && pwd)
site=https://codeload.github.com/litehtml/litehtml/tar.gz
style_repo=KrauseFx/markdown-to-html-github-style
style_site=https://codeload.github.com/$style_repo/tar.gz

checksum() { if command -v sha256sum > /dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }

if [ "${1:-}" = --update ]; then
    newest() { curl -fsSL -H 'Accept: application/vnd.github.sha' "https://api.github.com/repos/$1/commits/HEAD"; }
    new=$(newest litehtml/litehtml)
    file=$(mktemp)
    curl -fsSL --retry 3 -o "$file" "$site/$new"
    sum=$(checksum "$file")
    new_style=$(newest "$style_repo")
    curl -fsSL --retry 3 -o "$file" "$style_site/$new_style"
    sed -e "s/^litehtml=.*/litehtml=$new/" -e "s/^litehtml_sha256=.*/litehtml_sha256=$sum/" \
        -e "s/^style=.*/style=$new_style/" -e "s/^style_sha256=.*/style_sha256=$(checksum "$file")/" "$0" > "$file"
    cat "$file" > "$0"
    rm "$file"
    echo "litehtml $new, style $new_style"
    exec bash "$0"
fi

case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*)
        windows=1; library=cplitehtml.lib
        # The installer of LLVM does not add it to PATH by default.
        command -v clang++ > /dev/null || PATH="$PATH:$(cygpath -u "$PROGRAMFILES")/LLVM/bin" ;;
    *) windows=; library=libcplitehtml.a ;;
esac
cxx=${CXX:-clang++}
ar=${AR:-$(command -v llvm-ar || echo ar)}
flags=(-O2 -DNDEBUG -fvisibility=hidden -w)
# Blood links the same C runtime.
if [ -n "$windows" ]; then flags+=(-fms-runtime-lib=dll -D_CRT_SECURE_NO_WARNINGS); else flags+=(-fPIC); fi

stamp="$litehtml $style $cxx ${flags[*]} $(cat "$here"/native/* | checksum -)"
if [ -f "$here/lib/$library" ] && [ "$(cat "$here/lib/stamp" 2> /dev/null)" = "$stamp" ]; then exit 0; fi

# fetch NAME ADDRESS CHECKSUM TOP: a folder download/NAME with what is in the folder TOP of the archive.
fetch() {
    local to="$here/download/$1"
    if [ -d "$to" ]; then return; fi
    mkdir -p "$here/download"
    curl -fsSL --retry 3 -o "$to.tgz" "$2"
    if [ "$(checksum "$to.tgz")" != "$3" ]; then
        echo "$1 has another checksum than expected" >&2
        exit 1
    fi
    # Unpacked aside, so a folder that is there is a whole one.
    mkdir -p "$to.part"
    tar -xzf "$to.tgz" -C "$to.part"
    mv "$to.part/$4" "$to"
    rmdir "$to.part"
    rm "$to.tgz"
}
fetch "litehtml-$litehtml" "$site/$litehtml" "$litehtml_sha256" "litehtml-$litehtml"
fetch "style-$style" "$style_site/$style" "$style_sha256" "markdown-to-html-github-style-$style"
html="$here/download/litehtml-$litehtml"
css="$here/download/style-$style"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
{ echo 'extern const char github_like[] = R"css('; cat "$css/style.css"; echo ')css";'; } > "$work/style.cxx"
flags+=("-I$html/include" "-I$html/include/litehtml" "-I$html/src/gumbo/src")
if [ -n "$windows" ]; then flags+=("-I$html/src/gumbo/visualc/include"); fi
export cxx work
# One compiler for each processor. Gumbo is C.
printf '%s\0' "$here"/native/*.cxx "$work/style.cxx" "$html"/src/*.cpp "$html"/src/gumbo/src/*.c | xargs -0 -n 1 -P "$(getconf _NPROCESSORS_ONLN 2> /dev/null || echo 4)" \
    bash -c 'file=${!#}; case "$file" in *.c) kind="-x c -std=gnu99" ;; *) kind="-std=c++20" ;; esac
        "$cxx" $kind "${@:1:$#-1}" -c "$file" -o "$work/$(basename "$file" | tr . _).o"' build "${flags[@]}"

mkdir -p "$here/lib"
rm -f "$here/lib/$library"
"$ar" rcs "$here/lib/$library" "$work"/*.o
# The licenses ask for their text to go with the program.
{ echo "litehtml"; echo; cat "$html/LICENSE"; echo; echo; echo "Gumbo"; echo; cat "$html/src/gumbo/LICENSE"; echo; echo; echo "markdown-to-html-github-style"; echo; cat "$css/LICENSE"; } > "$here/lib/License.txt"
echo "$stamp" > "$here/lib/stamp"
echo "Built $library: litehtml $litehtml, style $style"
