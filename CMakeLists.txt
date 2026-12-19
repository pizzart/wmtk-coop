cmake_minimum_required(VERSION 3.25)

if(${CMAKE_SOURCE_DIR} STREQUAL ${CMAKE_BINARY_DIR})
  message(FATAL_ERROR "Prevented in-tree build. Please create a build directory outside of the wmtk-coop source code and call cmake from there")
endif()

if(POLICY CMP0048)
  cmake_policy(SET CMP0048 NEW)
endif()

if(POLICY CMP0074)
  cmake_policy(SET CMP0074 NEW)
endif()

if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()

# Default toolchain: widberg LLVM (clang-cl/lld-link, i386-pc-win32-msvc).
# Pass -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-toolchain.cmake for a MinGW-w64
# cross-build from Linux instead.
if(NOT CMAKE_TOOLCHAIN_FILE)
  include(cmake/widberg-toolchain.cmake)
endif()

project(wmtk-coop VERSION 0.1.0.0 LANGUAGES CXX)

set(CMAKE_BUILD_TYPE RelWithDebInfo)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON) # Generate compile_commands.json for clangd
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "")

if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  add_compile_options("/MT$<$<CONFIG:Debug>:d>" "/GR" "/GS-")
  add_link_options("/MANIFEST:NO")
endif()

add_compile_definitions("_CRT_SECURE_NO_DEPRECATE" "_CRT_SECURE_NO_WARNINGS")

set(CMAKE_CXX_STANDARD 23 CACHE INTERNAL "")
set(CMAKE_CXX_STANDARD_REQUIRED ON CACHE INTERNAL "")

# wmtk headers + generated wmtk.d.lua come from an existing checkout when
# available (WMTK_HEADERS_DIR or sibling ../wmtk), otherwise FetchContent
# clones and updates external/wmtk from git at configure time. When
# WMTK_GIT_TAG names a branch, GIT_REMOTE_UPDATE_STRATEGY CHECKOUT keeps the
# checkout on that branch's latest commit without pinned submodule updates.
include(FetchContent)
option(WMTK_USE_LOCAL_SIBLING "Use ../wmtk checkout when present" ON)
set(WMTK_GIT_REPOSITORY "https://github.com/pizzart/wmtk.git" CACHE STRING "Git repository containing wmtk headers")
set(WMTK_GIT_TAG "master" CACHE STRING "wmtk git branch/tag/commit")
set(WMTK_HEADERS_DIR "" CACHE PATH "Existing wmtk checkout for headers (skips FetchContent)")
set(WMTK_CHECKOUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/wmtk")
if(WMTK_HEADERS_DIR)
  set(WMTK_INCLUDE_DIR "${WMTK_HEADERS_DIR}/include")
elseif(WMTK_USE_LOCAL_SIBLING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../wmtk/include/wmtk/mod_api.h")
  set(WMTK_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../wmtk/include")
else()
  FetchContent_Declare(wmtk_headers
    GIT_REPOSITORY "${WMTK_GIT_REPOSITORY}"
    GIT_TAG "${WMTK_GIT_TAG}"
    GIT_SHALLOW TRUE
    GIT_SUBMODULES ""
    GIT_REMOTE_UPDATE_STRATEGY CHECKOUT
    SOURCE_DIR "${WMTK_CHECKOUT_DIR}"
    SOURCE_SUBDIR "no-cmake-subdir")
  FetchContent_MakeAvailable(wmtk_headers)
  set(WMTK_INCLUDE_DIR "${wmtk_headers_SOURCE_DIR}/include")
endif()

if(NOT EXISTS "${WMTK_INCLUDE_DIR}/wmtk/mod_api.h")
  message(FATAL_ERROR "wmtk headers not found at ${WMTK_INCLUDE_DIR}")
endif()

# Each directory src/<mod>/ is one mod. C++ sources in src/<mod>/cpp build
# into its DLL (src/<mod>/<mod>.dll); Lua sources under src/<mod>/lua deploy
# as the folder mod mods/<mod>/ in the game directory.
file(GLOB MOD_DIRS LIST_DIRECTORIES true CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/*")
foreach(MOD_DIR IN LISTS MOD_DIRS)
  if(NOT IS_DIRECTORY "${MOD_DIR}/cpp")
    continue()
  endif()
  get_filename_component(MOD_NAME "${MOD_DIR}" NAME)
  file(GLOB MOD_SOURCES CONFIGURE_DEPENDS "${MOD_DIR}/cpp/*.cpp")
  if(MOD_SOURCES)
    add_library(${MOD_NAME} SHARED ${MOD_SOURCES})
    set_target_properties(${MOD_NAME} PROPERTIES OUTPUT_NAME "${MOD_NAME}" PREFIX "")
    target_include_directories(${MOD_NAME} PRIVATE "${WMTK_INCLUDE_DIR}")
  endif()
endforeach()
