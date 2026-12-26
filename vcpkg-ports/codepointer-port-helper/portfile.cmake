set(VCPKG_POLICY_CMAKE_HELPER_PORT enabled)

file(INSTALL
    "${CMAKE_CURRENT_LIST_DIR}/vcpkg-port-config.cmake"
    "${CMAKE_CURRENT_LIST_DIR}/install-rules.cmake.in"
    DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
file(WRITE "${CURRENT_PACKAGES_DIR}/share/${PORT}/copyright" "Part of codepointer, see the LICENSE file there.\n")
