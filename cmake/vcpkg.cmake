# Sets up vcpkg. Must be included before project(), as this is when CMake loads
# the toolchain, which in turn builds and installs what vcpkg.json lists.
#
# The dependencies come from vcpkg, Qt does not: it is the one you installed. The
# overlay ports (vcpkg-ports/) need to build against that same Qt, but vcpkg builds
# them in a clean environment. So Qt is located here, and passed to the ports in
# environment variables which the overlay triplets (vcpkg-triplets/) let through.

if(NOT CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{CMAKE_TOOLCHAIN_FILE})
        set(CMAKE_TOOLCHAIN_FILE "$ENV{CMAKE_TOOLCHAIN_FILE}" CACHE FILEPATH "")
    elseif(DEFINED ENV{VCPKG_ROOT})
        file(TO_CMAKE_PATH "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" _vcpkg_toolchain)
        if(NOT EXISTS "${_vcpkg_toolchain}")
            message(FATAL_ERROR "VCPKG_ROOT is set, but ${_vcpkg_toolchain} does not exist")
        endif()
        set(CMAKE_TOOLCHAIN_FILE "${_vcpkg_toolchain}" CACHE FILEPATH "")
    else()
        message(FATAL_ERROR
            "vcpkg not found. Install it, and set the environment variable VCPKG_ROOT to "
            "its path (or pass -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake). "
            "See hack.md. To build without vcpkg, run get-code.sh and pass "
            "-DCODEPOINTER_WORK_OFFLINE=ON.")
    endif()
endif()

# QtCreator has its own vcpkg integration, which would replace the toolchain.
set(QT_CREATOR_SKIP_VCPKG_SETUP ON CACHE BOOL "")

# Look for the Qt which find_package(Qt6) is going to find later on.
# CMAKE_PREFIX_PATH may be the Qt directory, or its lib/cmake directory.
set(_qt_hints "")
if(Qt6_DIR)
    list(APPEND _qt_hints "${Qt6_DIR}/../../../bin")
endif()
set(_qt_env_prefixes "$ENV{CMAKE_PREFIX_PATH}")
if(NOT CMAKE_HOST_WIN32)
    string(REPLACE ":" ";" _qt_env_prefixes "${_qt_env_prefixes}")
endif()
foreach(_prefix IN LISTS CMAKE_PREFIX_PATH _qt_env_prefixes ITEMS "$ENV{QTDIR}" "$ENV{QT_ROOT_DIR}")
    if(_prefix)
        file(TO_CMAKE_PATH "${_prefix}" _prefix)
        list(APPEND _qt_hints "${_prefix}/bin" "${_prefix}/../../bin")
    endif()
endforeach()
if(QT_QMAKE_EXECUTABLE)
    get_filename_component(_qmake_dir "${QT_QMAKE_EXECUTABLE}" DIRECTORY)
    list(APPEND _qt_hints "${_qmake_dir}")
endif()

unset(_qmake)
find_program(_qmake NAMES qmake6 qmake HINTS ${_qt_hints} NO_CACHE)
set(_qt_version "")
if(_qmake)
    execute_process(COMMAND "${_qmake}" -query QT_VERSION
        OUTPUT_VARIABLE _qt_version OUTPUT_STRIP_TRAILING_WHITESPACE)
    execute_process(COMMAND "${_qmake}" -query QT_INSTALL_PREFIX
        OUTPUT_VARIABLE _qt_prefix OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()
if(NOT _qt_version VERSION_GREATER_EQUAL 6)
    message(FATAL_ERROR
        "Qt6 not found. Pass -DCMAKE_PREFIX_PATH=<path to Qt>, for example "
        "C:/Qt/6.12.1/msvc2022_64, or add its bin directory to PATH.")
endif()
message(STATUS "Using Qt ${_qt_version} from ${_qt_prefix}")
set(ENV{CMAKE_PREFIX_PATH} "${_qt_prefix}")
set(ENV{CODEPOINTER_QT_VERSION} "${_qt_version}")

# On Windows the triplet depends on the compiler, which is not known yet. It has to
# match the one Qt was built with anyway. Elsewhere the default of vcpkg is fine.
if(CMAKE_HOST_WIN32 AND NOT DEFINED VCPKG_TARGET_TRIPLET)
    execute_process(COMMAND "${_qmake}" -query QMAKE_XSPEC
        OUTPUT_VARIABLE _qt_spec OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(_qt_spec MATCHES "arm64")
        set(_triplet arm64-windows-static-md)
    elseif(_qt_spec MATCHES "msvc")
        set(_triplet x64-windows-static-md)
    else()
        set(_triplet x64-mingw-static)
    endif()
    set(VCPKG_TARGET_TRIPLET "${_triplet}" CACHE STRING "")
endif()

if(NOT CODEPOINTER_USE_QUTEPART)
    set(VCPKG_MANIFEST_NO_DEFAULT_FEATURES ON)
endif()
