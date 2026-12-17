#!/usr/bin/env bash
# Build wmtk-coop (MinGW cross-compile) and deploy coop.dll + mods/*.lua into
# the WALL-E game mods folder.
#
# Usage:
#   ./deploy.sh
#   WMTK_GAME_DIR=/path/to/WALL-E ./deploy.sh
#   WMTK_COOP_BUILD_DIR=build-other ./deploy.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

BUILD_DIR="${WMTK_COOP_BUILD_DIR:-build-mingw}"
GAME_DIR="${WMTK_GAME_DIR:-/home/pizzart/.local/share/bottles/bottles/WALL-E/drive_c/Program Files (x86)/WALL-E/WALL-E}"

DLL="$BUILD_DIR/coop.dll"
MODS_DIR="$GAME_DIR/mods"

cmake -S . -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo

cmake --build "$BUILD_DIR"

if [[ ! -f "$DLL" ]]; then
  echo "error: expected DLL not found: $DLL" >&2
  exit 1
fi

if [[ ! -f "$GAME_DIR/WALL-E.exe" ]]; then
  echo "error: WALL-E.exe not found in game dir: $GAME_DIR" >&2
  echo "       set WMTK_GAME_DIR to the folder containing WALL-E.exe" >&2
  exit 1
fi

mkdir -p "$MODS_DIR"
cp -f "$DLL" "$MODS_DIR/coop.dll"
cp -f mods/*.lua "$MODS_DIR/"

echo "deployed:"
echo "  $MODS_DIR/coop.dll"
echo "  $MODS_DIR/*.lua"
