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

# wmtk headers + generated wmtk.d.lua come from the external/wmtk git
# submodule when initialized. WMTK_HEADERS_DIR can point at another wmtk
# checkout; otherwise fall back to FetchContent (sibling checkout or git URL).
include(FetchContent)
set(WMTK_SUBMODULE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/wmtk")
set(WMTK_GIT_REPOSITORY "" CACHE STRING "Git repository containing wmtk headers")
if(NOT WMTK_GIT_REPOSITORY)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../wmtk/.git")
    set(WMTK_GIT_REPOSITORY "${CMAKE_CURRENT_SOURCE_DIR}/../wmtk")
  else()
    set(WMTK_GIT_REPOSITORY "https://github.com/pizzart/wmtk.git")
  endif()
endif()
set(WMTK_GIT_TAG "master" CACHE STRING "wmtk git branch/tag/commit")
set(WMTK_HEADERS_DIR "" CACHE PATH "Existing wmtk checkout for headers (skips FetchContent)")
if(WMTK_HEADERS_DIR)
  set(WMTK_INCLUDE_DIR "${WMTK_HEADERS_DIR}/include")
elseif(EXISTS "${WMTK_SUBMODULE_DIR}/include/wmtk/mod_api.h")
  set(WMTK_INCLUDE_DIR "${WMTK_SUBMODULE_DIR}/include")
else()
  FetchContent_Declare(wmtk_headers
    GIT_REPOSITORY "${WMTK_GIT_REPOSITORY}"
    GIT_TAG "${WMTK_GIT_TAG}"
    GIT_SHALLOW TRUE
    GIT_SUBMODULES ""
    SOURCE_SUBDIR "no-cmake-subdir")
  FetchContent_MakeAvailable(wmtk_headers)
  set(WMTK_INCLUDE_DIR "${wmtk_headers_SOURCE_DIR}/include")
endif()

if(NOT EXISTS "${WMTK_INCLUDE_DIR}/wmtk/mod_api.h")
  message(FATAL_ERROR "wmtk headers not found at ${WMTK_INCLUDE_DIR}")
endif()

# External mod DLL loaded from mods/ before Lua mods.
add_library(wmtk_coop SHARED src/patches_mixin.cpp)
set_target_properties(wmtk_coop PROPERTIES OUTPUT_NAME "coop" PREFIX "")
target_include_directories(wmtk_coop PRIVATE "${WMTK_INCLUDE_DIR}")
