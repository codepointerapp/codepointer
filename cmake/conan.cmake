# Uses the packages built by conan-create-all. Must be included before project(), as
# this is when CMake loads the toolchain.

if(NOT CMAKE_TOOLCHAIN_FILE)
    set(_conan_toolchain "${CMAKE_CURRENT_SOURCE_DIR}/conan-deps/conan_toolchain.cmake")
    if(NOT EXISTS "${_conan_toolchain}")
        message(FATAL_ERROR
            "The dependencies are not built yet. Run conan-create-all.sh (on Windows "
            "conan-create-all.bat) once, and configure again. See hack.md. To build "
            "without Conan, run get-code.sh and pass -DCODEPOINTER_WORK_OFFLINE=ON.")
    endif()
    set(CMAKE_TOOLCHAIN_FILE "${_conan_toolchain}" CACHE FILEPATH "")
endif()

# QtCreator has its own Conan integration, which does not know about recipes/
set(QT_CREATOR_SKIP_CONAN_SETUP ON CACHE BOOL "")
