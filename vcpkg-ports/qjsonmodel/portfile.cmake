vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO dridk/QJsonModel
    REF ee005a26089fe5ab32a73abb9bca89ff758af302
    SHA512 38d15001ccc8188e8981e710b7e1a616d7523307ef802d6d86d1c23f7e841156d7d55a7dd9c6a973c09ba1fc43cc908512fd952c1b7f71f31b2a45ab427ee778
    HEAD_REF master
)

# Upstream always builds also a shared library, only the static one is needed.
file(APPEND "${SOURCE_PATH}/CMakeLists.txt"
    "\nset_target_properties(QJsonModelShared PROPERTIES EXCLUDE_FROM_ALL ON)\n")

# QJsonModelStatic links to an object library, whose code it already contains.
codepointer_port_add_install_rules(
    SOURCE_PATH "${SOURCE_PATH}"
    PACKAGE_NAME QJsonModel
    TARGETS QJsonModelStatic
    HEADERS include
    LINK_LIBRARIES Qt6::Core Qt6::Gui Qt6::Widgets
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME QJsonModel CONFIG_PATH lib/cmake/QJsonModel)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
