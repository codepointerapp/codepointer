include_guard(GLOBAL)

# Most of the libraries used by codepointer are meant to be used by
# add_subdirectory(), and have no install rules. This appends them to the
# CMakeLists.txt of the library, so find_package(<PACKAGE_NAME>) works.
# The targets keep the names they have when built by add_subdirectory().
#
# codepointer_port_add_install_rules(
#     SOURCE_PATH <path>
#     PACKAGE_NAME <name>         - name for find_package()
#     TARGETS <target>...
#     HEADERS <dir>               - relative to SOURCE_PATH
#     [NAMESPACE <ns::>]
#     [INCLUDE_DESTINATION <dir>] - default: include
#     [LINK_LIBRARIES <lib>...]   - what users of the targets link to.
#                                   Default: as defined by the library
# )
function(codepointer_port_add_install_rules)
    cmake_parse_arguments(PARSE_ARGV 0 arg ""
        "SOURCE_PATH;PACKAGE_NAME;HEADERS;NAMESPACE;INCLUDE_DESTINATION"
        "TARGETS;LINK_LIBRARIES")
    if(NOT arg_INCLUDE_DESTINATION)
        set(arg_INCLUDE_DESTINATION include)
    endif()
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/install-rules.cmake.in"
        "${arg_SOURCE_PATH}/codepointer-install-rules.cmake" @ONLY)
    file(APPEND "${arg_SOURCE_PATH}/CMakeLists.txt"
        "\ninclude(\"\${CMAKE_CURRENT_LIST_DIR}/codepointer-install-rules.cmake\")\n")
endfunction()
