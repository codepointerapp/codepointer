#!/bin/sh

# Builds the Conan packages codepointer depends on, and sets up conan-deps/, which
# CMakeLists.txt uses. Packages which are already built are not built again. Run
# this once, and again after modifying a recipe or changing Qt.
#
# Usage: ./conan-create-all.sh [arguments for "conan install"]
#   ./conan-create-all.sh -s build_type=Debug
#
# Needs Conan 2, and Qt: set QTDIR, or have its qmake in the PATH. To use a profile
# other than "default", set CONAN_DEFAULT_PROFILE.

set -e
cd "$(dirname "$0")"

if [ -z "$CONAN_DEFAULT_PROFILE" ]; then
    conan profile detect --exist-ok
fi

for recipe in recipes/*/; do
    conan export "$recipe"
done

conan install . --output-folder=conan-deps --build=missing \
    -pr:a "${CONAN_DEFAULT_PROFILE:-default}" -pr:a cmake/conan-profile "$@"
