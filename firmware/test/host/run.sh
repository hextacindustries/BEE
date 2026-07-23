#!/usr/bin/env bash
# Compile + run the persistence-engine host unit tests with g++ (MinGW-w64).
# Locates g++ on PATH, else the winget WinLibs install. Compiles test_persist.cpp plus any
# pure-logic sources under firmware/src/mod/persist, links, and runs. Exit code = failing
# assert count (0 == pass).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../../src"   # firmware/src

GXX="$(command -v g++ 2>/dev/null || true)"
if [ -z "$GXX" ]; then
  GXX="$(ls /c/Users/*/AppData/Local/Microsoft/WinGet/Packages/BrechtSanders.WinLibs*/mingw64/bin/g++.exe 2>/dev/null | head -1 || true)"
fi
if [ -z "$GXX" ]; then echo "ERROR: no g++ found (PATH or WinLibs)"; exit 127; fi

# Pure-logic sources compiled alongside the tests (none exist until Task 1+).
PURE=$(ls "$SRC"/mod/persist/*.cpp 2>/dev/null || true)

echo "using: $GXX"
"$GXX" -std=gnu++17 -Wall -Wextra -I "$SRC" -I "$HERE" \
  "$HERE/test_persist.cpp" $PURE \
  -o "$HERE/test_persist.exe"

"$HERE/test_persist.exe"
