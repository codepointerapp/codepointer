vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO palacaze/image-viewer
    REF 125ea784f93327b471cd9b6b156285e40e70280a
    SHA512 17fdf6c76de540ae98579442206a106897d9bb6e64c734849dbf8b4d9916d6c2721a0e9031c684e0a3922f25f5bad2749b7b56f3ed37e762e55c6877fc5955ab
    HEAD_REF master
)

# The install rules are available only in the standalone build, which also
# forces a shared library and the example.
vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt" "set(BUILD_SHARED_LIBS ON)" "")
vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt" "add_subdirectory(example)" "")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DPIV_PREFERRED_QT_VERSION=6
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME PalImageViewer CONFIG_PATH lib/cmake/PalImageViewer)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
