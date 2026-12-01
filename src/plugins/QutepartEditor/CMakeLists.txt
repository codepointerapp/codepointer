# Qutepart text editor backend.
#
# Included by the top-level CMakeLists.txt only when CODEPOINTER_USE_QUTEPART is
# enabled, and after the `codepointer` target has been created. Everything the
# build needs to know about Qutepart lives here: the dependency itself, the
# backend sources, and the link interface. Disabling the option removes the
# dependency from the build without the rest of the project having to know.

set(DISABLE_QUTEPART_TESTS on)
set(QUTEPART_TESTS OFF)
set(QUTEPART_DEMO  OFF)

if (CODEPOINTER_WORK_OFFLINE)
    add_subdirectory("lib/qutepart-cpp")
else()
    CPMAddPackage("gh:diegoiast/qutepart-cpp#5dffbcf3071cccbb641eba1ca0e171a543c1f926")
endif()

target_sources(codepointer PRIVATE
    src/plugins/QutepartEditor/QutepartEditor.cpp
    src/plugins/QutepartEditor/QutepartEditor.h
    src/plugins/QutepartEditor/QutepartEditorFactory.cpp
    src/plugins/QutepartEditor/QutepartEditorFactory.h
    src/plugins/QutepartEditor/QutepartEditorPlugin.cpp
    src/plugins/QutepartEditor/QutepartEditorPlugin.h
)

target_link_libraries(codepointer PUBLIC qutepart)

# Exposed to main.cpp, which only registers the plugin and initialises the
# Qutepart resources when the backend is part of the build.
target_compile_definitions(codepointer PRIVATE CODEPOINTER_USE_QUTEPART)
