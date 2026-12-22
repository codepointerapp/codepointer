#! /bin/bash

set -x
set -e

BUILD_TYPE="OFFICIAL"
NAME_SUFFIX=""

if [ "$1" = "--ce" ]; then
  BUILD_TYPE="CE"
  NAME_SUFFIX="-ce"
fi

APP_NAME="codepointer"
# Base version from src/version.in.h. This script builds a developer build, so
# it gets "-dev" (see CMakeLists.txt).
APP_VERSION="$(sed -n 's/^#define[[:space:]]*CODEPOINTER_VERSION_BASE[[:space:]]*"\([^"]*\)".*/\1/p' src/version.in.h)-dev"
if [ "$APP_VERSION" = "-dev" ]; then
  echo "Could not read CODEPOINTER_VERSION_BASE from src/version.in.h" >&2
  exit 1
fi
QT_VERSION="6.12.1"

HOME="${HOME:-$(getent passwd "$(id -u)" | cut -d: -f6)}"

NAME="${APP_NAME}-v${APP_VERSION}${NAME_SUFFIX}-x86_64"
QTDIR="${HOME}/qt/${QT_VERSION}/gcc_64"
export matrix_config_build_dir=ubuntu-gcc
export PATH=$QTDIR/bin:$PATH
export LD_LIBRARY_PATH=$QTDIR/lib:$LD_LIBRARY_PATH
export OUTPUT=dist/$NAME.AppImage
export QMAKE="${QTDIR}/bin/qmake"

if [ ! -x ${QMAKE} ]; then
    echo "Could not find qmake at ${QMAKE}"
    exit -1
fi

# without this, the process does not work on some systems
# export NO_STRIP=true

# Some distros use ccache on differnt locations, arch vs debian/ubuntu
if [ -x /usr/lib/ccache/clang-22 ] && [ -x /usr/lib/ccache/clang++-22 ]; then
    export CC="/usr/lib/ccache/clang-22"
    export CXX="/usr/lib/ccache/clang++-22"
elif [ -x /usr/lib/ccache/bin/clang ] && [ -x /usr/lib/ccache/bin/clang++ ]; then
    export CC="/usr/lib/ccache/bin/clang"
    export CXX="/usr/lib/ccache/bin/clang++"
elif command -v clang >/dev/null 2>&1 && command -v clang++ >/dev/null 2>&1; then
    export CC="$(command -v clang)"
    export CXX="$(command -v clang++)"
else
    echo "No usable clang found!" >&2
fi

rm -fr "build/${matrix_config_build_dir}"
rm -fr "dist"

cmake -B "build/${matrix_config_build_dir}" -DCMAKE_BUILD_TYPE=Release -DBUILD_VERSION=${BUILD_TYPE} -DCODEPOINTER_WORK_OFFLINE=ON -G Ninja
cmake --build   "build/${matrix_config_build_dir}" --parallel --config Release
cmake --install "build/${matrix_config_build_dir}" --prefix dist/${matrix_config_build_dir}/usr

rm -fr dist/${APP_NAME}
mkdir -p dist/${APP_NAME}/
ln -s  ../${matrix_config_build_dir}/usr/ dist/${APP_NAME}/$NAME
tar -cjhvf dist/$NAME.tar.bz2 -C dist/${APP_NAME} .

# Qt plugin does not bundle the needed plugins, do this manually
mkdir -p "dist/${matrix_config_build_dir}/usr/plugins/iconengines/"
mkdir -p "dist/${matrix_config_build_dir}/usr/plugins/platforms/"
cp -arv $QTDIR/plugins/iconengines/* "dist/${matrix_config_build_dir}/usr/plugins/iconengines/" || true;
cp -arv $QTDIR/plugins/platforms/*.so "dist/${matrix_config_build_dir}/usr/plugins/platforms/" || true
cp -arv $QTDIR/plugins/platform-themes/*.so "dist/${matrix_config_build_dir}/usr/plugins/platform-themes/" || true

# Bundle the Wayland platform plugin and the Qt Wayland client module, so the
# AppImage runs natively on Wayland instead of falling back to XWayland.
# Qt 6.10+ ships a single "libqwayland.so" platform plugin; Qt 5 used
# "libqwayland-egl.so;libqwayland-generic.so".
export EXTRA_PLATFORM_PLUGINS="libqwayland.so"
export EXTRA_QT_MODULES="waylandclient"

# libwayland-client.so.0 is on linuxdeploy's default exclude list, force it in.
# Only the x86_64 copy: a plain search of /usr/lib also finds the i386 build
# (/usr/lib/i386-linux-gnu), which would get bundled into lib32/.
WAYLAND_CLIENT_LIB="$(find /usr/lib/x86_64-linux-gnu /usr/lib64 /usr/lib -path '*/i386-linux-gnu/*' -prune -o -name 'libwayland-client.so.0' -print 2>/dev/null | head -n1 || true)"

wget -nc --no-verbose "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage"
wget -nc --no-verbose "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage"
chmod +x linuxdeploy*.AppImage

export ARCH=x86_64 
if [ -n "${WAYLAND_CLIENT_LIB}" ]; then
    ./linuxdeploy-x86_64.AppImage --appdir "dist/${matrix_config_build_dir}" --plugin qt --output appimage \
        --library "${WAYLAND_CLIENT_LIB}"
else
    ./linuxdeploy-x86_64.AppImage --appdir "dist/${matrix_config_build_dir}" --plugin qt --output appimage
fi
