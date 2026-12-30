#!/usr/bin/env bash
# Cross-compile all Windows binaries with Zig's clang + mingw-w64 (no MSVC needed).
set -euo pipefail
cd "$(dirname "$0")"
ZIG="python3 -m ziglang"
OUT=dist
mkdir -p "$OUT"
FLAGS="-O2 -std=c++17 -fno-exceptions -DUNICODE -D_UNICODE -DNDEBUG -static -s"
LIBS="-ld3d11 -ldxgi -luuid -ldxguid"

build() { # target outfile kind srcs... -- libs
  local tgt=$1 out=$2 kind=$3; shift 3
  echo "  $out"
  $ZIG c++ -target $tgt $FLAGS $kind -o "$OUT/$out" "$@"
}

for T in x86_64 x86; do
  TGT=$T-windows-gnu
  SUF=$([ $T = x86_64 ] && echo 64 || echo 32)
  build $TGT cadence$SUF.dll -shared src/hook/hook.cpp $LIBS
  if [ $T = x86_64 ]; then EXE=cadence.exe; else EXE=cadence32.exe; fi
  build $TGT $EXE -municode src/launcher/cadence.cpp
done
build x86_64-windows-gnu paceprobe.exe "-municode -mwindows" src/probe/paceprobe.cpp $LIBS -lshell32
build x86_64-windows-gnu rtssctl.exe "" src/rtssctl/rtssctl.cpp -ladvapi32
rm -f "$OUT"/*.lib "$OUT"/*.pdb
ls -la "$OUT"
