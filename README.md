# wmtk-coop

Local split-screen co-op mod for [wmtk](https://github.com/pizzart/wmtk).

Also acts as a template for other mods.

This repository holds the co-op-specific Lua mods and the external mod DLL
that registers the mixin C handlers used by `patches.lua`.

## Layout

```
CMakeLists.txt          builds one <mod>.dll per src/<mod>/cpp directory
deploy.sh               builds and deploys each src/<mod>/ into mods/<mod>/
src/
  <mod>/                one mod, named after the directory
    cpp/                all *.cpp compiled into <mod>.dll
    lua/                folder mod files (_META.lua, init.lua, *.lua)
  coop/                 co-op mod
    cpp/
      patches_mixin.cpp mixin.inject_c C handlers
    lua/
      _META.lua         metadata (dlls = { "coop.dll" })
      init.lua          entry: loads local modules, returns _wmtk.hooks + exports
      coop.lua          split-screen co-op state machine + ImGui panel
      patches.lua       engine crash/gameplay fixes via wmtk mixin API
      asm.lua           asm.build byte builder
      dbg.lua           debug/inspection helpers
  zzrtcprobe.lua        temporary RTC diagnostic probe
external/wmtk/          gitignored wmtk checkout (public headers + generated
                        wmtk.d.lua for LuaLS); CMake fetches/updates it from git
                        at configure time, or uses sibling ../wmtk locally
cmake/                  MinGW / widberg LLVM toolchains
```

Add a mod by creating `src/<name>/cpp` and/or `src/<name>/lua`; the folder
name is the DLL and game mod folder name.

## Building

Requires `i686-w64-mingw32-gcc/g++`, CMake, Ninja and Git.

```sh
cmake -B build-mingw -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-mingw
# produces build-mingw/coop.dll
```

CI / Windows native builds use the same toolchain as wmtk/fmtk (clang-cl + lld-link).

## Deploying

Copy each `src/<mod>/<mod>.dll` and `src/<mod>/lua/*.lua` into the game's
`mods/<mod>/` folder next to `dinput8.dll`, or run:

```sh
./deploy.sh
```

Set `WMTK_GAME_DIR` in the environment or in `.env` next to `deploy.sh`
(see `.env.example`).

wmtk core loads `_META.dlls` for each folder mod before running `init.lua`,
so the C handlers registered by `coop.dll` are ready when `patches.lua`
installs its mixin hooks.

## Bugs / improvements

Refer to [TODO.md](TODO.md)
