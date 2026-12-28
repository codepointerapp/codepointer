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

# The versions are the ones in the Conan recipes
for recipe in recipes/*/conanfile.py; do
    repo_path=$(sed -n 's|.*url="https://github.com/\(.*\)\.git".*|\1|p' "$recipe")
    release=$(sed -n 's|.*commit="\([^"]*\)".*|\1|p' "$recipe")

    clone_or_update_repo "${repo_path%%/*}" "${repo_path##*/}" "$release"
done
