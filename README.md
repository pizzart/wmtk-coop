# wmtk-coop

Local split-screen co-op mod for [wmtk](https://github.com/pizzart/wmtk).

Also acts as a template for other mods.

This repository holds the co-op-specific Lua mods and the external mod DLL
that registers the mixin C handlers used by `patches.lua`.

## Layout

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
