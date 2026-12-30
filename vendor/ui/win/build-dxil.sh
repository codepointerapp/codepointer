#!/bin/sh
# Build the offline-compiled Windows signed SM 6.0 DXIL shader header.
# Only an HLSL edit needs dxc; --check compares both shaders.hlsl and the
# checked-in bytecode body against the header's SHA-256 manifest without dxc.
set -eu
LC_ALL=C
export LC_ALL
cd "$(dirname "$0")"

src=shaders.hlsl
header=shaders_dxil.inc
tmp_dir=""
stage_header=""

cleanup() {
    d="$tmp_dir"
    tmp_dir=""
    s="$stage_header"
    stage_header=""
    if [ -n "$d" ]; then
        rm -rf -- "$d"
    fi
    if [ -n "$s" ]; then
        rm -f -- "$s"
    fi
}
trap cleanup EXIT
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

reject_cr() {
    target="$1"
    label="$2"
    nocr="$tmp_dir/nocr.tmp"
    if ! tr -d '\r' < "$target" > "$nocr"; then
        echo "build-dxil.sh: failed scanning $label for CR bytes" >&2
        exit 1
    fi
    if ! cmp -s "$nocr" "$target"; then
        rm -f -- "$nocr"
        echo "build-dxil.sh: $label contains CR bytes (CRLF); use canonical LF" >&2
        exit 1
    fi
    rm -f -- "$nocr"
}

sha256_file() {
    file="$1"
    if command -v shasum >/dev/null 2>&1; then
        out=$(shasum -a 256 -b < "$file") || return 1
    elif command -v sha256sum >/dev/null 2>&1; then
        out=$(sha256sum -b < "$file") || return 1
    else
        echo "build-dxil.sh: need shasum or sha256sum" >&2
        return 1
    fi
    # Extract the first whitespace-delimited field without masking exit codes or globbing.
    set -f
    set -- $out
    set +f
    raw_digest=${1:-}
    case "$raw_digest" in
        *[!0-9a-fA-F]*)
            echo "build-dxil.sh: invalid SHA-256 digest: $raw_digest" >&2
            return 1
            ;;
    esac
    if [ "${#raw_digest}" -ne 64 ]; then
        echo "build-dxil.sh: unexpected SHA-256 digest length: ${#raw_digest}" >&2
        return 1
    fi
    case "$raw_digest" in
        *[A-F]*)
            digest_tmp="$tmp_dir/digest.tmp"
            printf '%s' "$raw_digest" > "$digest_tmp" || return 1
            digest=$(tr 'A-F' 'a-f' < "$digest_tmp") || return 1
            rm -f -- "$digest_tmp"
            ;;
        *)
            digest="$raw_digest"
            ;;
    esac
    printf '%s' "$digest"
}

write_manifest() {
    printf '%s\n' \
        "// Offline-compiled signed DXIL (Shader Model 6.0) bytecode for pkg/ui/win/shaders.hlsl." \
        "// Regenerate with sh pkg/ui/win/build-dxil.sh (dxc -T vs_6_0 / ps_6_0 -O3 -WX -Qstrip_debug -Qstrip_reflect)." \
        "// Source SHA-256: $1" \
        "// Bytecode SHA-256: $2" \
        "// Runtime startup compiles 0 shaders and loads 0 external shader-compiler DLLs."
}

emit_dxil_array() {
    entry="$1"
    dxil_path="$2"
    hex_path="$tmp_dir/$entry.hex"
    od -An -tx1 -v "$dxil_path" > "$hex_path"
    # BINMODE=3 forces binary LF stdout on Windows gawk and is a harmless variable on POSIX awk.
    awk -v BINMODE=3 -v entry="$entry" '
        BEGIN {
            digits = "0123456789abcdef"
            for (k = 1; k <= 16; k++) h[substr(digits, k, 1)] = k - 1
            n = 0
            bad = 0
        }
        {
            for (i = 1; i <= NF; i++) {
                tok = tolower($i)
                if (length(tok) != 2 || !(substr(tok, 1, 1) in h) || !(substr(tok, 2, 1) in h)) {
                    printf "build-dxil.sh: unexpected hex token \"%s\" for %s\n", $i, entry > "/dev/stderr"
                    bad = 1
                    exit 1
                }
                b[n++] = h[substr(tok, 1, 1)] * 16 + h[substr(tok, 2, 1)]
            }
        }
        END {
            if (bad) exit 1
            if (n < 28) {
                printf "build-dxil.sh: %s is too short (%d bytes)\n", entry, n > "/dev/stderr"
                exit 1
            }
            if (b[0] != 68 || b[1] != 88 || b[2] != 66 || b[3] != 67) {
                printf "build-dxil.sh: %s is not a DXBC container\n", entry > "/dev/stderr"
                exit 1
            }
            sz = b[24] + b[25] * 256 + b[26] * 65536 + b[27] * 16777216
            if (sz != n) {
                printf "build-dxil.sh: %s DXBC size mismatch (header=%d actual=%d)\n", entry, sz, n > "/dev/stderr"
                exit 1
            }
            signed = 0
            for (i = 4; i < 20; i++) {
                if (b[i] != 0) signed = 1
            }
            if (!signed) {
                printf "build-dxil.sh: %s is unsigned (zero DXBC digest)\n", entry > "/dev/stderr"
                exit 1
            }
            printf "static const uint8_t ui_dxil_%s[] = {\n", entry
            for (i = 0; i < n; i++) {
                if (i % 16 == 0) printf "    "
                printf "0x%02X", b[i]
                if (i + 1 < n) {
                    if (i % 16 == 15) printf ",\n"
                    else printf ", "
                } else {
                    printf "\n"
                }
            }
            printf "};\n\n"
        }
    ' "$hex_path"
}

case "${1:-}" in
    --check)
        tmp_dir=$(mktemp -d "${TMPDIR:-/tmp}/ui-dxil.XXXXXXXX")
        if [ ! -s "$src" ] || [ ! -s "$header" ]; then
            echo "Stale DXIL shader header: run sh pkg/ui/win/build-dxil.sh" >&2
            exit 1
        fi
        reject_cr "$src" "$src"
        reject_cr "$header" "$header"
        line6=$(sed -n '6p' "$header")
        if [ "$line6" != "#pragma once" ]; then
            echo "Stale DXIL shader header: run sh pkg/ui/win/build-dxil.sh" >&2
            exit 1
        fi
        tail -n +6 "$header" > "$tmp_dir/body.inc"
        src_hash=$(sha256_file "$src") || exit 1
        body_hash=$(sha256_file "$tmp_dir/body.inc") || exit 1
        write_manifest "$src_hash" "$body_hash" > "$tmp_dir/want.hdr"
        head -n 5 "$header" > "$tmp_dir/got.hdr"
        if cmp -s "$tmp_dir/want.hdr" "$tmp_dir/got.hdr"; then
            exit 0
        fi
        echo "Stale DXIL shader header: run sh pkg/ui/win/build-dxil.sh" >&2
        exit 1
        ;;
    "") ;;
    *) echo "usage: $0 [--check]" >&2; exit 2 ;;
esac

dxc_bin="${DXC:-}"
if [ -z "$dxc_bin" ]; then
    if command -v dxc >/dev/null 2>&1; then
        dxc_bin=$(command -v dxc)
    elif command -v dxc.exe >/dev/null 2>&1; then
        dxc_bin=$(command -v dxc.exe)
    else
        echo "build-dxil.sh: dxc not found (set DXC=/path/to/dxc or install Windows SDK)" >&2
        exit 1
    fi
fi

tmp_dir=$(mktemp -d "${TMPDIR:-/tmp}/ui-dxil.XXXXXXXX")
reject_cr "$src" "$src"
body="$tmp_dir/body.inc"
printf '#pragma once\n#include <stdint.h>\n\n' > "$body"

for spec in \
    quad_vs:vs_6_0 \
    quad_fs:ps_6_0 \
    vibrancy_fs:ps_6_0 \
    tri_vs:vs_6_0 \
    tri_fs:ps_6_0 \
    glyph_vs:vs_6_0 \
    glyph_fs:ps_6_0 \
    stroke_vs:vs_6_0 \
    stroke_fs:ps_6_0 \
    image_vs:vs_6_0 \
    image_fs:ps_6_0 \
    dcomp_vs:vs_6_0 \
    dcomp_fs:ps_6_0 \
    glyph_ct_vs:vs_6_0 \
    glyph_ct_fs:ps_6_0
do
    entry=${spec%%:*}
    profile=${spec##*:}
    out="$tmp_dir/$entry.dxil"
    "$dxc_bin" -T "$profile" -E "$entry" -O3 -WX -Qstrip_debug -Qstrip_reflect -Fo "$out" "$src"
    emit_dxil_array "$entry" "$out" >> "$body"
done

reject_cr "$body" "generated body"
src_hash=$(sha256_file "$src") || exit 1
body_hash=$(sha256_file "$body") || exit 1
# Stage beside $header so replacement stays atomic when TMPDIR is on another filesystem.
stage_header="$header.tmp.$$"
{
    write_manifest "$src_hash" "$body_hash"
    cat "$body"
} > "$stage_header"
reject_cr "$stage_header" "generated $header"
mv -f -- "$stage_header" "$header"
stage_header=""
