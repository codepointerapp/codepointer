#!/usr/bin/env bash
# Downloads Scintilla and Lexilla and builds them, with the files of native/, into lib/. Blood compiles C
# but not C++, so this has to run once before `blood build`. It does nothing when lib/ is up to date.
#
# Usage: build.sh             CXX and AR name the tools; clang++ and llvm-ar or ar are the defaults
#        build.sh --update    moves the versions below to the newest ones, and builds those
set -euo pipefail

scintilla=570
scintilla_sha256=cc9a20bb7ce9fdd8f4ef32a7ba69fa252fcab47f80a149acaa4f5dd597ea1d01
lexilla=560
lexilla_sha256=25a093ead6b57eb0babbc0b6726e2b6919b1449441a86c476184ee1d24ecd730

# The languages the app knows, see app/plugins/ScintillaEditor/languages.blood.
lexers="Asm Bash Batch CPP CSS Cmake Dart Diff HTML JSON Lua Make Markdown Pascal Perl PowerShell
    Props Python Ruby Rust SQL TOML YAML Zig"

here=$(cd "$(dirname "$0")" && pwd)
site=https://www.scintilla.org

checksum() { if command -v sha256sum > /dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }

if [ "${1:-}" = --update ]; then
    for name in scintilla lexilla; do
        page=$(tr '[:lower:]' '[:upper:]' <<< "${name:0:1}")${name:1}Download.html
        new=$(curl -fsSL "$site/$page" | grep -oE "$name[0-9]+\.tgz" | head -1 | tr -dc 0-9)
        file=$(mktemp)
        curl -fsSL --retry 3 -o "$file" "$site/$name$new.tgz"
        sed -e "s/^$name=.*/$name=$new/" -e "s/^${name}_sha256=.*/${name}_sha256=$(checksum "$file")/" "$0" > "$file"
        cat "$file" > "$0"
        rm "$file"
        echo "$name $new"
    done
    exec bash "$0"
fi

case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*)
        windows=1; library=cpscintilla.lib
        # The installer of LLVM does not add it to PATH by default.
        command -v clang++ > /dev/null || PATH="$PATH:$(cygpath -u "$PROGRAMFILES")/LLVM/bin" ;;
    *) windows=; library=libcpscintilla.a ;;
esac
cxx=${CXX:-clang++}
ar=${AR:-$(command -v llvm-ar || echo ar)}
flags=(-std=c++20 -O2 -DNDEBUG -fvisibility=hidden -w)
# Blood links the same C runtime.
if [ -n "$windows" ]; then flags+=(-fms-runtime-lib=dll -D_CRT_SECURE_NO_WARNINGS); else flags+=(-fPIC); fi

stamp="$scintilla $lexilla $lexers $cxx ${flags[*]} $(checksum "$here/native/port.cxx") $(checksum "$here/native/blood.cxx")"
if [ -f "$here/lib/$library" ] && [ "$(cat "$here/lib/stamp" 2> /dev/null)" = "$stamp" ]; then exit 0; fi

fetch() {
    local name=$1 version=$2 sha=$3 to="$here/download/$1$2"
    [ -d "$to" ] && return
    mkdir -p "$here/download"
    curl -fsSL --retry 3 -o "$to.tgz" "$site/$name$version.tgz"
    if [ "$(checksum "$to.tgz")" != "$sha" ]; then
        echo "$name$version.tgz has another checksum than expected" >&2
        exit 1
    fi
    # Unpacked aside, so a folder that is there is a whole one.
    mkdir -p "$to.part"
    tar -xzf "$to.tgz" -C "$to.part"
    mv "$to.part/$name" "$to"
    rmdir "$to.part"
    rm "$to.tgz"
}
fetch scintilla "$scintilla" "$scintilla_sha256"
fetch lexilla "$lexilla" "$lexilla_sha256"

sci="$here/download/scintilla$scintilla"
lex="$here/download/lexilla$lexilla"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

sources=("$here"/native/*.cxx "$sci"/src/*.cxx "$lex"/lexlib/*.cxx)
for l in $lexers; do sources+=("$lex/lexers/Lex$l.cxx"); done
flags+=("-I$sci/include" "-I$sci/src" "-I$lex/include" "-I$lex/lexlib")
export cxx work
# One compiler for each processor.
printf '%s\0' "${sources[@]}" | xargs -0 -n 1 -P "$(getconf _NPROCESSORS_ONLN 2> /dev/null || echo 4)" \
    bash -c '"$cxx" "${@:1:$#-1}" -c "${!#}" -o "$work/$(basename "${!#}" .cxx).o"' build "${flags[@]}"

mkdir -p "$here/lib"
rm -f "$here/lib/$library"
"$ar" rcs "$here/lib/$library" "$work"/*.o
# The license asks for its text to go with the program.
cat "$sci/License.txt" > "$here/lib/License.txt"
echo "$stamp" > "$here/lib/stamp"
echo "Built $library: Scintilla $scintilla, Lexilla $lexilla"
