vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO diegoiast/command-palette-widget
    REF 1f235e66774642885f98047bcc6b83b3e24d0327
    SHA512 c166089272b4fe0df605a6f2f41d2683c6cb1bc413e0e48d8065819785749f5bec4bf258e8503d14419069b66897c0b863b56f507cd48be1c1dd523c725dd266
    HEAD_REF main
)

codepointer_port_add_install_rules(
    SOURCE_PATH "${SOURCE_PATH}"
    PACKAGE_NAME CommandPaletteWidget
    TARGETS CommandPaletteWidget
    HEADERS include
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DCOMMAND_PALLETE_ENABLE_TESTS=OFF
        -DCOMMAND_PALLETE_BUILD_EXAMPLE=OFF
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME CommandPaletteWidget CONFIG_PATH lib/cmake/CommandPaletteWidget)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
