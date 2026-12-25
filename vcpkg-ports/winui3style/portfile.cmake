vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO JulienMaille/WinUI3Style
    REF 788e2c7c607005ccae51881e2499daee7fe340c7
    SHA512 d4836cae6a12b14eab888b863e5650069a221de3349d0cfde4df7c035bd964c7f2aad45830b46106ac65aa0a5b13a3ddbe5c15b9a5985b08821ce875d9dc1f86
    HEAD_REF main
)

# Same target name as when using add_subdirectory()
vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt" "NAMESPACE WinUI3::" "")
vcpkg_replace_string("${SOURCE_PATH}/src/lib/CMakeLists.txt" "EXPORT_NAME Widgets" "EXPORT_NAME winui3style")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DWINUI3STYLE_STATIC=ON
        -DWINUI3STYLE_BUILD_PLUGIN=OFF
        -DWINUI3STYLE_BUILD_DEMO=OFF
        -DWINUI3STYLE_BUILD_BENCHMARKS=OFF
        -DWINUI_ENABLE_TESTS=OFF
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME WinUI3Style CONFIG_PATH lib/cmake/WinUI3Style)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
