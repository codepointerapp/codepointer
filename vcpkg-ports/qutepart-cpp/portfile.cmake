vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO diegoiast/qutepart-cpp
    REF 5dffbcf3071cccbb641eba1ca0e171a543c1f926
    SHA512 929b8278a999b38bbf284afecebf00732c38e21d2aafbb5f393eaed782606d1a800ae72baf495bccc838f4b22b8c1f00c9b6d296e361e66c02d37f52d94d31b3
    HEAD_REF main
)

codepointer_port_add_install_rules(
    SOURCE_PATH "${SOURCE_PATH}"
    PACKAGE_NAME qutepart
    TARGETS qutepart
    HEADERS include
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DQUTEPART_TESTS=OFF
        -DQUTEPART_USE_CMAKEFORMAT=OFF
        -DQUTEPART_USE_MOLD=OFF
    MAYBE_UNUSED_VARIABLES
        QUTEPART_USE_MOLD # not available on Windows
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME qutepart CONFIG_PATH lib/cmake/qutepart)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
