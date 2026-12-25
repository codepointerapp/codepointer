#!/bin/sh

set -e

clone_or_update_repo() {
    owner="$1"
    repo="$2"
    release="$3"
    target_dir="lib/$repo"

    if [ -d "$target_dir" ]; then
        printf "Updating %s" "$target_dir"
        (cd "$target_dir" && git fetch -q origin)
    else
        printf "Cloning %s (gh:%s/%s)" "$target_dir" "$owner" "$repo"
        git clone -q "https://github.com/$owner/$repo" "$target_dir"
        (
            cd "$target_dir"
            git remote add github "git@github.com:$owner/$repo"
        )
    fi
    printf "."

    printf " Updating to %s" "$release"
    (
        cd "$target_dir"
        if ! git checkout -q "$release" 2>/dev/null &&
           ! git checkout -q "origin/$release" 2>/dev/null; then
            echo "Failed to checkout $release for $repo. Falling back to master/main."
            exit 1
        fi
    )
    echo "."
}

# The versions are the ones in the vcpkg ports. A port may download more than one
# repository, the first one is the library itself.
for portfile in vcpkg-ports/*/portfile.cmake; do
    repo_path=$(awk '$1 == "REPO" { print $2; exit }' "$portfile")
    release=$(awk '$1 == "REF" { print $2; exit }' "$portfile")

    if [ -n "$repo_path" ] && [ -n "$release" ]; then
        clone_or_update_repo "${repo_path%%/*}" "${repo_path##*/}" "$release"
    fi
done
