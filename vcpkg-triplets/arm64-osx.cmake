set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)

# The ports are built against an external Qt, see cmake/vcpkg.cmake. Listing the
# variables here makes them visible to the ports, and makes vcpkg rebuild the
# ports when they change (when using another Qt).
set(VCPKG_ENV_PASSTHROUGH CMAKE_PREFIX_PATH CODEPOINTER_QT_VERSION)
