# Secondary build for compile-checking on Linux (clang-cl + xwin).
# The primary build is foo_winamp_skins.sln (Visual Studio 2026).
# Source lists are read from the .vcxproj files so both builds stay in sync.
cmake_minimum_required(VERSION 3.25)
set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type")
project(foo_winamp_skins C CXX RC)

get_filename_component(REPO ${CMAKE_SOURCE_DIR}/.. ABSOLUTE)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

set(SDK ${REPO}/3rdParty/foobar2000_sdk)

add_compile_definitions(UNICODE _UNICODE WIN32 _WINDOWS)
add_compile_options(/EHsc /Zc:__cplusplus /utf-8 /GR
)
# The SDK is not clang-clean; silence them, our target re-enables warnings.
set_property(DIRECTORY APPEND PROPERTY COMPILE_OPTIONS $<$<NOT:$<STREQUAL:$<TARGET_PROPERTY:NAME>,foo_winamp_skins>>:-Wno-everything>)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  include(cmake/case_shim.cmake)
  make_case_shim(${CMAKE_BINARY_DIR}/case-shim)
  include_directories(SYSTEM ${CMAKE_BINARY_DIR}/case-shim)
endif()
include_directories(SYSTEM ${SDK} ${SDK}/foobar2000)

# Read <ClCompile Include="..."> entries from a vcxproj.
function(vcxproj_sources out vcxproj)
  file(READ ${vcxproj} _xml)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${vcxproj})
  string(REGEX MATCHALL "<ClCompile Include=\"[^\"]+\"" _items "${_xml}")
  get_filename_component(_dir ${vcxproj} DIRECTORY)
  set(_srcs)
  foreach(_i ${_items})
    string(REGEX REPLACE "<ClCompile Include=\"([^\"]+)\"" "\\1" _f "${_i}")
    string(REPLACE "\\" "/" _f "${_f}")
    list(APPEND _srcs ${_dir}/${_f})
  endforeach()
  set(${out} ${_srcs} PARENT_SCOPE)
endfunction()

function(sdk_lib name vcxproj)
  vcxproj_sources(_srcs ${vcxproj})
  add_library(${name} STATIC ${_srcs})
endfunction()

sdk_lib(pfc                      ${SDK}/pfc/pfc.vcxproj)
sdk_lib(foobar2000_SDK           ${SDK}/foobar2000/SDK/foobar2000_SDK.vcxproj)
sdk_lib(foobar2000_component_client ${SDK}/foobar2000/foobar2000_component_client/foobar2000_component_client.vcxproj)

if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86")
  set(FB2K_PLATFORM Win32)
else()
  set(FB2K_PLATFORM x64)
endif()

# --- the component ---
vcxproj_sources(COMPONENT_SRCS ${REPO}/foo_winamp_skins.vcxproj)
# FreeType, compiled in with our module list (the .vcxproj sets the same per-file definitions).
set(FT_SRCS ${COMPONENT_SRCS})
list(FILTER FT_SRCS INCLUDE REGEX "/3rdParty/freetype/")
set_source_files_properties(${FT_SRCS} PROPERTIES
  COMPILE_DEFINITIONS "FT2_BUILD_LIBRARY;FT_CONFIG_MODULES_H=\"modern/freetype_modules.h\";_CRT_SECURE_NO_WARNINGS"
  COMPILE_OPTIONS "-Wno-everything")
add_library(foo_winamp_skins SHARED ${COMPONENT_SRCS} ${REPO}/src/common/foo_winamp_skins.rc)
target_include_directories(foo_winamp_skins PRIVATE ${REPO}/src ${REPO}/3rdParty/miniz)
target_include_directories(foo_winamp_skins SYSTEM PRIVATE ${REPO}/3rdParty ${REPO}/3rdParty/freetype/include)
target_compile_definitions(foo_winamp_skins PRIVATE MINIZ_NO_STDIO MINIZ_NO_ARCHIVE_WRITING_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
set_source_files_properties(${REPO}/3rdParty/miniz/miniz.c ${REPO}/3rdParty/columns_ui-sdk/ui_extension.cpp PROPERTIES COMPILE_OPTIONS "-Wno-everything")
target_compile_options(foo_winamp_skins PRIVATE -W4 -Wshadow
  -Wno-microsoft-include -Wno-pragma-pack -Wno-unknown-pragmas -Wno-nonportable-include-path -Wno-unused-command-line-argument)
target_link_libraries(foo_winamp_skins PRIVATE
  foobar2000_component_client foobar2000_SDK pfc
  ${SDK}/foobar2000/shared/shared-${FB2K_PLATFORM}.lib
  user32 gdi32 shell32 comctl32 comdlg32 ole32 uuid shlwapi winmm msimg32 windowscodecs)

# Our art and fonts for modern skins (parts/), zipped next to the DLL and the harness as the package ships them.
file(GLOB_RECURSE PARTS_FILES CONFIGURE_DEPENDS RELATIVE ${REPO}/parts ${REPO}/parts/*)
set(PARTS_ZIP ${CMAKE_BINARY_DIR}/foo_winamp_skins-parts.zip)
list(TRANSFORM PARTS_FILES PREPEND ${REPO}/parts/ OUTPUT_VARIABLE PARTS_DEPS)
add_custom_command(OUTPUT ${PARTS_ZIP}
  COMMAND ${CMAKE_COMMAND} -E rm -f ${PARTS_ZIP}
  COMMAND ${CMAKE_COMMAND} -E tar cf ${PARTS_ZIP} --format=zip -- ${PARTS_FILES}
  WORKING_DIRECTORY ${REPO}/parts DEPENDS ${PARTS_DEPS} VERBATIM)
add_custom_target(parts_zip ALL DEPENDS ${PARTS_ZIP})

# --- development harness for the modern skin engine (not shipped) ---
file(GLOB MODERN_SRCS ${REPO}/src/modern/*.cpp)
add_executable(modern_harness ${REPO}/unix/harness/modern_harness.cpp ${MODERN_SRCS} ${REPO}/3rdParty/miniz/miniz.c ${FT_SRCS})
target_include_directories(modern_harness PRIVATE ${REPO}/src ${REPO}/3rdParty/miniz)
target_include_directories(modern_harness SYSTEM PRIVATE ${REPO}/3rdParty/freetype/include)
target_compile_definitions(modern_harness PRIVATE MINIZ_NO_STDIO MINIZ_NO_ARCHIVE_WRITING_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
set_source_files_properties(${REPO}/3rdParty/miniz/miniz.c TARGET_DIRECTORY modern_harness PROPERTIES COMPILE_OPTIONS "-Wno-everything")
target_compile_options(modern_harness PRIVATE -W4 -Wno-unused-parameter -Wno-microsoft-include -Wno-unused-command-line-argument)
target_link_libraries(modern_harness PRIVATE user32 gdi32 ole32 windowscodecs)
set_target_properties(modern_harness PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_options(modern_harness PRIVATE /Z7)
target_link_options(modern_harness PRIVATE /DEBUG)

# --- captures portable Winamp's skinned windows for comparison (not shipped) ---
add_executable(winamp_capture ${REPO}/unix/harness/winamp_capture.cpp)
target_compile_options(winamp_capture PRIVATE -W4 -Wno-unused-parameter -Wno-unused-command-line-argument)
target_link_libraries(winamp_capture PRIVATE user32 gdi32 ole32 windowscodecs)
set_target_properties(winamp_capture PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")

# --- test helper component for skintest's foobar2000 profiles (not shipped): /skintest_tracks: ---
add_library(foo_skintest SHARED ${REPO}/unix/harness/foo_skintest.cpp)
target_include_directories(foo_skintest SYSTEM PRIVATE ${REPO}/3rdParty)
target_compile_options(foo_skintest PRIVATE -W4 -Wno-unused-parameter -Wno-microsoft-include -Wno-pragma-pack -Wno-unknown-pragmas -Wno-nonportable-include-path -Wno-unused-command-line-argument)
target_link_libraries(foo_skintest PRIVATE foobar2000_component_client foobar2000_SDK pfc ${SDK}/foobar2000/shared/shared-${FB2K_PLATFORM}.lib
  user32 gdi32 shell32 comctl32 comdlg32 ole32 uuid shlwapi winmm)

# --- test helper plug-in for skintest's Winamp captures (not shipped; x86: the test Winamp is 32-bit) ---
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86")
  add_library(gen_skintest SHARED ${REPO}/unix/harness/gen_skintest.cpp)
  target_compile_options(gen_skintest PRIVATE -W4 -Wno-unused-parameter -Wno-unused-command-line-argument)
  target_link_libraries(gen_skintest PRIVATE user32)
  set_target_properties(gen_skintest PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
  # loads gen_skintest before Winamp loads gen_ff (harness/in_skintest.cpp)
  add_library(in_skintest SHARED ${REPO}/unix/harness/in_skintest.cpp)
  target_compile_options(in_skintest PRIVATE -W4 -Wno-unused-parameter -Wno-unused-command-line-argument)
  set_target_properties(in_skintest PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

# --- restores a minimized Windows Sandbox window before skintest sends it a job (not shipped) ---
add_executable(sandbox_window ${REPO}/unix/harness/sandbox_window.cpp)
target_compile_options(sandbox_window PRIVATE -W4 -Wno-unused-command-line-argument)
target_link_libraries(sandbox_window PRIVATE user32)
set_target_properties(sandbox_window PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")

# --- captures foo_winamp_skins' windows in a portable test foobar2000 (not shipped) ---
add_executable(fb2k_capture ${REPO}/unix/harness/fb2k_capture.cpp)
target_compile_options(fb2k_capture PRIVATE -W4 -Wno-unused-parameter -Wno-unused-command-line-argument)
target_link_libraries(fb2k_capture PRIVATE user32 gdi32 ole32 windowscodecs)
set_target_properties(fb2k_capture PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
