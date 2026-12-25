# Downloads the icons for a build using CODEPOINTER_WORK_OFFLINE, which does not do
# this itself. Run it inside the build directory: cmake -P <path to this file>

include("${CMAKE_CURRENT_LIST_DIR}/icons-breeze.cmake")
download_breeze_icons(6.4.0)
