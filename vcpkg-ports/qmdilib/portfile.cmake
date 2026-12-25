vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO diegoiast/qmdilib
    REF c110d0d24820808dbd16c20c79d6512e3a6aef66
    SHA512 e233c13aea8269ac20d87cee28b133757bf1c04beb7c37e9d74e657c88cf0e47263f092621572262e3b7f103f5e9dfeed95bd9c99f4b37afc2bf79f2ba80a3f0
    HEAD_REF main
)

codepointer_port_add_install_rules(
    SOURCE_PATH "${SOURCE_PATH}"
    PACKAGE_NAME qmdilib
    TARGETS qmdilib
    HEADERS src
    INCLUDE_DESTINATION include/qmdilib
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DQMDILIB_BUILD_EXAMPLES=OFF
        -DQMDILIB_TESTS=OFF
        -DQMDILIB_USE_CMAKEFORMAT=OFF
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME qmdilib CONFIG_PATH lib/cmake/qmdilib)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

# codepointer compiles the plugin framework, which is part of the demos.
file(INSTALL
    "${SOURCE_PATH}/demos/common"
    "${SOURCE_PATH}/demos/plugin-demo"
    DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}/demos")
file(APPEND "${CURRENT_PACKAGES_DIR}/share/${PORT}/qmdilibConfig.cmake"
    "set(qmdilib_SOURCE_DIR \"\${CMAKE_CURRENT_LIST_DIR}\")\n")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/COPYING")
