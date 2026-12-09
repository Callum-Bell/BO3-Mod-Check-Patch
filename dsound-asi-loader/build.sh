#!/bin/sh
# Builds dsound.dll (minimal ASI loader) with MinGW-w64. See BUILDING.md.
set -e
cd "$(dirname "$0")"
x86_64-w64-mingw32-g++ -O2 -std=c++17 -c asi_loader.cpp
x86_64-w64-mingw32-gcc -c stubs.S
x86_64-w64-mingw32-g++ -shared -s -static -static-libgcc -static-libstdc++ -o dsound.dll \
  asi_loader.o stubs.o dsound.def -Wl,--build-id=none -Wl,--no-insert-timestamp
sha256sum dsound.dll 2>/dev/null || true
