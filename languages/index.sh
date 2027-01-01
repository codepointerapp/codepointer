#!/usr/bin/env bash
# Writes index.ini from the files of the languages. Run it when a language is new or has another version.
set -euo pipefail
cd "$(dirname "$0")"
{
    echo "# All languages here, to find out what is new without reading every file. Written by index.sh."
    for file in *.ini; do
        [ "$file" = index.ini ] && continue
        printf '\n[%s]\n' "${file%.ini}"
        # Both stand at the top, before the first list and section.
        tr -d '\r' < "$file" | sed -n -e '/^\[/q' -e '/^name = /p' -e '/^version = /p'
        printf 'file = "%s"\n' "$file"
    done
} > index.ini.new
mv index.ini.new index.ini
