# The Flatpak SDK has no Conan. When running inside flatpak-builder, clone the
# dependencies into lib/ (unless they are there already), and build them from there.

if(DEFINED ENV{FLATPAK_BUILDER_BUILDDIR})
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/lib/qmdilib" OR
       NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/lib/qutepart-cpp")
        execute_process(COMMAND sh ./get-code.sh
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            RESULT_VARIABLE _result)
        if(NOT _result EQUAL 0)
            message(FATAL_ERROR "get-code.sh failed: ${_result}")
        endif()
    endif()
    set(CODEPOINTER_WORK_OFFLINE ON CACHE BOOL "" FORCE)
endif()
