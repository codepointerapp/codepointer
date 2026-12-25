vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO leon-bckl/lsp-framework
    REF a4389dda08c8151446826b3c23e38f7e7d1407cc
    SHA512 81823a077e0aad70b268db002368df24c71c6315f09d80dc675207bbd4bd5cbf6a28299d0f7986b66360fe7277e251937c4af6f2d0cd21f37ca36915e7e0f60c
    HEAD_REF master
)

# Same target name as when using add_subdirectory()
vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt" "NAMESPACE lsp::" "")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME lsp CONFIG_PATH lib/cmake/lsp)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
