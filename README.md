# wmtk-coop

WALL-E local split-screen co-op mod for
[wmtk](../wmtk) (WALL-E Modding ToolKit).

This repository holds the co-op-specific Lua mods and the external mod DLL
that registers the mixin C handlers used by `patches.lua`.

## Layout

```
CMakeLists.txt          builds coop.dll (external wmtk mod DLL)
src/patches_mixin.cpp   mixin.inject_c C handlers (gmp_bind, rtc captures,
                        cam_clear_unsetup, ...)
mods/                   Lua mods deployed to the game's mods/ folder
  coop.lua              split-screen co-op state machine + ImGui panel
  patches.lua           engine crash/gameplay fixes via wmtk mixin API
  asm.lua               asm.build byte builder
  dbg.lua               debug/inspection helpers
  zzrtcprobe.lua        temporary RTC diagnostic probe
wmtk.d.lua              LuaLS annotations for the wmtk mod API
cmake/                  MinGW / widberg LLVM toolchains
```

The wmtk public headers (`include/wmtk/mod_api.h`, `mixin_api.h`,
`helpers.h`) are fetched as a git dependency by CMake. By default the build
uses the sibling `../wmtk` checkout when present; override
`-DWMTK_GIT_REPOSITORY=<url>` and `-DWMTK_GIT_TAG=<ref>` for a pushed repo.

## Building (Linux MinGW cross-compile)

Requires `i686-w64-mingw32-gcc/g++`, CMake, Ninja and Git.

```sh
cmake -B build-mingw -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-mingw
# produces build-mingw/coop.dll
```

CI / Windows native builds use the same `cmake/widberg-toolchain.cmake` as
wmtk (clang-cl + lld-link).

## Deploying

Copy `coop.dll` and `mods/*.lua` into the game's `mods/` folder next to
`dinput8.dll`, or run:

```sh
./deploy.sh
```

wmtk core loads every `mods/*.dll` before loading `mods/*.lua`, so the C
handlers registered by `coop.dll` are ready when `patches.lua` installs its
mixin hooks.
