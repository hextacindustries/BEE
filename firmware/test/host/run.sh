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

# Pure-logic sources compiled alongside the tests (none exist until Task 1+). Only the
# dependency-free files: the module glue (persist.cpp) pulls in Arduino/ESP headers and is
# verified by the firmware build, not here. The TLV serializer (proto/tlv.cpp) is host-safe.
PURE=$(ls "$SRC"/mod/persist/*.cpp 2>/dev/null | grep -v '/persist\.cpp$' || true)
[ -f "$SRC/proto/tlv.cpp" ] && PURE="$PURE $SRC/proto/tlv.cpp"
[ -f "$SRC/core/claim_core.cpp" ] && PURE="$PURE $SRC/core/claim_core.cpp"

echo "using: $GXX"
STATUS=0

"$GXX" -std=gnu++17 -Wall -Wextra -I "$SRC" -I "$HERE" \
  "$HERE/test_persist.cpp" $PURE \
  -o "$HERE/test_persist.exe"
"$HERE/test_persist.exe" || STATUS=1

if [ -f "$HERE/test_tlv_recon.cpp" ]; then
  "$GXX" -std=gnu++17 -Wall -Wextra -I "$SRC" -I "$HERE" \
    "$HERE/test_tlv_recon.cpp" $PURE \
    -o "$HERE/test_tlv_recon.exe"
  "$HERE/test_tlv_recon.exe" || STATUS=1
fi

if [ -f "$HERE/test_tlv_name.cpp" ]; then
  "$GXX" -std=gnu++17 -Wall -Wextra -I "$SRC" -I "$HERE" \
    "$HERE/test_tlv_name.cpp" $PURE \
    -o "$HERE/test_tlv_name.exe"
  "$HERE/test_tlv_name.exe" || STATUS=1
fi

if [ -f "$HERE/test_claim.cpp" ]; then
  "$GXX" -std=gnu++17 -Wall -Wextra -I "$SRC" -I "$HERE" \
    "$HERE/test_claim.cpp" $PURE \
    -o "$HERE/test_claim.exe"
  "$HERE/test_claim.exe" || STATUS=1
fi

exit $STATUS
