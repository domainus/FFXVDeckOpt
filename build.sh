#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
x86_64-w64-mingw32-g++ -O2 -std=c++17 -shared \
    -static -static-libgcc -static-libstdc++ \
    -Wl,--enable-stdcall-fixup \
    src/ffxv_opt.cpp src/d3d11.def \
    -o d3d11.dll \
    -ldxguid -luuid
ls -lh d3d11.dll
objdump -p d3d11.dll | grep -A 15 "Export Table"
