cmake_minimum_required(VERSION 3.24)
project(gesher_pr644_launcher LANGUAGES C CXX RC)

# Diagnostic branch only: build the unchanged production targets with the same
# compiler, global definitions and options, without configuring unrelated AOSP.
get_filename_component(GESHER_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_BUILD_TYPE RelWithDebInfo)
add_compile_definitions(
  GESHER USE_MINGW WIN32_LEAN_AND_MEAN NOMINMAX NOGDI _USE_MATH_DEFINES
  __STDC_FORMAT_MACROS __STDC_CONSTANT_MACROS __STDC_LIMIT_MACROS
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 _FILE_OFFSET_BITS=64
  _POSIX_THREAD_SAFE_FUNCTIONS)
add_compile_options(-mno-ms-bitfields -fno-exceptions
  $<$<COMPILE_LANGUAGE:CXX>:-fsized-deallocation>)
add_link_options(-static -s)

# Use the complete production authority target and its Win32 dependencies.
add_subdirectory("${GESHER_ROOT}/compat/usb_storage" authority)

# The standalone Win32 launcher target from cmake/aosp/shell.cmake. Its only
# generated input embeds the repository icon, with the same resolved path as
# the production configure_file call.
file(READ "${GESHER_ROOT}/compat/shell/gesher_launch.rc.in" launcher_resource)
string(REPLACE "@CMAKE_SOURCE_DIR@" "${GESHER_ROOT}" launcher_resource "${launcher_resource}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gesher_launch.rc" "${launcher_resource}")
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/gesher_launch_icon.obj
  COMMAND ${CMAKE_RC_COMPILER} -i ${CMAKE_CURRENT_BINARY_DIR}/gesher_launch.rc
    -o ${CMAKE_CURRENT_BINARY_DIR}/gesher_launch_icon.obj -O coff
  DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/gesher_launch.rc
    ${GESHER_ROOT}/tools/package/gesher.ico
  VERBATIM)
add_executable(gesher-launch WIN32 ${GESHER_ROOT}/compat/shell/gesher_launch.cc
  ${CMAKE_CURRENT_BINARY_DIR}/gesher_launch_icon.obj)
target_compile_options(gesher-launch PRIVATE -Wall -Wextra -Werror -municode)
target_link_options(gesher-launch PRIVATE -municode)
target_link_libraries(gesher-launch PRIVATE user32 gdi32 shell32 ole32 advapi32 bcrypt)
