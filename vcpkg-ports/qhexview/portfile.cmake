vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Dax89/QHexView
    REF 34b69cd0965c4e7abfeadc867b23702eacba0082
    SHA512 ef0fe589a0ff8d179b10c096508616d18c7fc4d3a7b4708ccefc168558b7adc2d74ae4a1cb98f750cf9c5277ede21aab499cdbda11c0923afd57c27759c0e298
    HEAD_REF 5.0
)

codepointer_port_add_install_rules(
    SOURCE_PATH "${SOURCE_PATH}"
    PACKAGE_NAME QHexView
    TARGETS QHexView
    HEADERS include
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DQHEXVIEW_BUILD_EXAMPLE=OFF
        -DQHEXVIEW_ENABLE_DIALOGS=ON
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME QHexView CONFIG_PATH lib/cmake/QHexView)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
