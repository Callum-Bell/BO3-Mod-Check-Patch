#!/bin/sh
# Builds BO3-Mod-Check-Patch.asi with MinGW-w64 from MinHook source. See BUILDING.md.
# (The Visual Studio solution still works the normal way; this script is for reproducing
#  the release binary byte-for-byte.)
set -e
cd "$(dirname "$0")"
MINHOOK=${MINHOOK:-./minhook}
MINHOOK_COMMIT=1e2fe868bfae031db0013b4a51b73bd294ec23d6
if [ ! -d "$MINHOOK" ]; then
  git clone https://github.com/TsudaKageyu/minhook.git "$MINHOOK"
  git -C "$MINHOOK" checkout "$MINHOOK_COMMIT"
fi
mkdir -p build/inc && echo '#include <windows.h>' > build/inc/Windows.h   # MinGW headers are lower-case
cd build
x86_64-w64-mingw32-gcc -O2 -c ../$MINHOOK/src/buffer.c ../$MINHOOK/src/hook.c ../$MINHOOK/src/trampoline.c ../$MINHOOK/src/hde/hde64.c -I../$MINHOOK/include
x86_64-w64-mingw32-g++ -O2 -std=c++17 -Iinc -I../BO3-Mod-Check-Patch -c ../BO3-Mod-Check-Patch/dllmain.cpp
x86_64-w64-mingw32-g++ -shared -s -static -static-libgcc -static-libstdc++ -o BO3-Mod-Check-Patch.asi \
  dllmain.o buffer.o hook.o trampoline.o hde64.o -Wl,--build-id=none -Wl,--no-insert-timestamp
sha256sum BO3-Mod-Check-Patch.asi 2>/dev/null || true
