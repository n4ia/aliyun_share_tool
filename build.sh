#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CXX="${CXX:-g++}"
CXXFLAGS=(-std=c++17 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -D_FILE_OFFSET_BITS=64 -pthread -I"$ROOT/src")
COMMON=("$ROOT/src/common.cpp" "$ROOT/src/fileio.cpp" "$ROOT/src/batch.cpp")

mkdir -p "$ROOT/bin"

"$CXX" "${CXXFLAGS[@]}" "${COMMON[@]}" "$ROOT/src/jpgpack.cpp" -o "$ROOT/bin/jpgpack"
"$CXX" "${CXXFLAGS[@]}" "${COMMON[@]}" "$ROOT/src/jpgrestore.cpp" -o "$ROOT/bin/jpgrestore"

echo "Built $ROOT/bin/jpgpack and $ROOT/bin/jpgrestore"
