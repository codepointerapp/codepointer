vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO alex-spataru/QSimpleUpdater
    REF e474328219af4a432fd105f0bf449f4fe421c1e5
    SHA512 2d1f9123f5a9ae40fcaa4e7a56143ecc00d222ca7c298e52a62414f6e1a16bd0a0876398d118395653c60b8e29acf72f5854a0a894d17d695e891e3e743ad8ad
    HEAD_REF master
)

# The installed target points to include/, but the header is installed elsewhere.
vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt"
    "DESTINATION \${CMAKE_INSTALL_INCLUDEDIR}/QSimpleUpdater"
    "DESTINATION \${CMAKE_INSTALL_INCLUDEDIR}")

# Same target name as when using add_subdirectory()
vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt" "NAMESPACE QSimpleUpdater::" "")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DQSIMPLE_UPDATER_BUILD_TESTS=OFF
        -DQSIMPLE_UPDATER_INSTALL=ON
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME QSimpleUpdater CONFIG_PATH lib/cmake/QSimpleUpdater)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE.md")
