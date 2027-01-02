#!/usr/bin/env bash
# Names the version of a build on GitHub Actions: the tag that is built, or the start of the SHA-1 of the commit.
# Writes it into app/version.blood, and as CODEPOINTER_VERSION into the environment of the next steps. A build that is not made
# there keeps "dev". Windows and macOS take only numbers and dots: CODEPOINTER_NUMBER has those of a tag such as blood-0.1.0,
# or else of the package.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
if [[ "${GITHUB_REF:-}" == refs/tags/* ]]; then
    version=${GITHUB_REF#refs/tags/}
    # It is also a part of the names of files.
    version=${version//[^A-Za-z0-9._-]/-}
elif [[ -n "${GITHUB_SHA:-}" ]]; then
    version=${GITHUB_SHA::7}
else
    version=dev
fi
number=
if [[ "${GITHUB_REF:-}" == refs/tags/* ]]; then number=$(sed -n 's/^\(blood-\)\{0,1\}v\{0,1\}\([0-9][0-9.]*[0-9]\).*/\2/p' <<< "$version"); fi
[[ -n "$number" ]] || number=$(sed -n 's/^ *version: "\(.*\)".*/\1/p' "$here/../flavors/ce/package.blood")
file="$here/../app/version.blood"
sed "s/^pub const NAME: str = .*/pub const NAME: str = \"$version\"/" "$file" > "$file.new"
mv "$file.new" "$file"
grep -qF "\"$version\"" "$file"
if [[ -n "${GITHUB_ENV:-}" ]]; then
    echo "CODEPOINTER_VERSION=$version" >> "$GITHUB_ENV"
    echo "CODEPOINTER_NUMBER=$number" >> "$GITHUB_ENV"
fi
echo "$version"
