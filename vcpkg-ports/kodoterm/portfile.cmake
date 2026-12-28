vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO diegoiast/KodoTerm
    REF b36e30a25063ca4d86ab8b2608cc4d97c8832c44
    SHA512 aefaabda6474e09d3457b96f602676eeecbc833a6755ff45039a35c5f7cfc56bd9f4bf2e99440edeed81d229b4fbca364635d77c20790a60775db524433a4eb9
    HEAD_REF main
)

# Must match the commit used by FetchContent_Declare() in KodoTerm.
vcpkg_from_github(
    OUT_SOURCE_PATH VTERM_SOURCE_PATH
    REPO neovim/libvterm
    REF 934bc2fbf21800ac3458a499df8820ca5fb45fd3
    SHA512 f1cc6dfba8ddd230792428384215c72361b1024f7029eaf38592277b363458e6f6d392585fd1810e9385fa7eb8962f8b739b18d9951fde3899ee95423e541b7b
    HEAD_REF nvim
)

# KodoTerm.hpp includes vterm.h
file(COPY "${VTERM_SOURCE_PATH}/include/vterm.h" "${VTERM_SOURCE_PATH}/include/vterm_keycodes.h"
    DESTINATION "${SOURCE_PATH}/include")

codepointer_port_add_install_rules(
    SOURCE_PATH "${SOURCE_PATH}"
    PACKAGE_NAME KodoTerm
    NAMESPACE KodoTerm::
    TARGETS KodoTerm vterm
    HEADERS include
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DBUILD_EXAMPLES=OFF
        "-DFETCHCONTENT_SOURCE_DIR_LIBVTERM=${VTERM_SOURCE_PATH}"
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME KodoTerm CONFIG_PATH lib/cmake/KodoTerm)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE" "${VTERM_SOURCE_PATH}/LICENSE")
