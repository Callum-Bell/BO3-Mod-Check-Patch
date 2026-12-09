# Building

The release files are two binaries:

| File | Source | Goes in |
|---|---|---|
| `dsound.dll` | `dsound-asi-loader/` | BO3 folder (replaces Ultimate ASI Loader) |
| `BO3-Mod-Check-Patch.asi` | `BO3-Mod-Check-Patch/` | `plugins\` |

Plus `BO3-Mod-Check-Patch/BO3-Mod-Check-Patch.ini` (mod compatibility list), which goes in `plugins\` next to the .asi.

Both binaries are built with MinGW-w64 and are reproducible: building the same source with the
same toolchain gives byte-for-byte identical files (timestamps and build IDs are switched off).

## Toolchain used for the release

- Ubuntu 24.04 (WSL works too)
- `apt install mingw-w64` which gives:
  - `gcc-mingw-w64-x86-64-win32` 13.2.0-6ubuntu1+26.1 (GCC 13, win32 thread model)
  - `binutils-mingw-w64-x86-64` 2.41.90.20240122-1ubuntu1+11.4
  - `mingw-w64` (headers/CRT) 11.0.1-3build1
- `git` (the plugin build fetches MinHook)
- MinHook (plugin only): https://github.com/TsudaKageyu/minhook at commit
  `1e2fe868bfae031db0013b4a51b73bd294ec23d6`, built from source (the MSVC `Lib/minhook.x64.lib`
  can't be linked by MinGW)

A different GCC/binutils/MinGW version will still produce working files, but not byte-identical ones.

## dsound.dll (minimal ASI loader)

```sh
sh dsound-asi-loader/build.sh
```

Output: `dsound-asi-loader/dsound.dll`

Expected SHA-256 (release build):
`ba918d183b457217aadb8ce87ae9a13e0e108b0c61f2c2c78d2835d89f5d67ac`

What the script does:
```sh
x86_64-w64-mingw32-g++ -O2 -std=c++17 -c asi_loader.cpp
x86_64-w64-mingw32-gcc -c stubs.S
x86_64-w64-mingw32-g++ -shared -s -static -static-libgcc -static-libstdc++ -o dsound.dll \
  asi_loader.o stubs.o dsound.def -Wl,--build-id=none -Wl,--no-insert-timestamp
```

- `dsound.def` gives the DLL the same 12 exports and ordinals as Windows' dsound.dll
  (BO3 imports ordinal 11, `DirectSoundCreate8`).
- `stubs.S` is one `jmp` per export through a table that `asi_loader.cpp` fills from
  `System32\dsound.dll` at load (GAS syntax, so this file is MinGW-only).
- It only needs `kernel32.dll` and `msvcrt.dll` (no VC++ redistributable).

## BO3-Mod-Check-Patch.asi

```sh
sh build-mingw.sh
```

Output: `build/BO3-Mod-Check-Patch.asi` (clones MinHook into `./minhook` at the pinned commit if it isn't there)

Expected SHA-256 (release build):
`724f0768180bf67e8c377dd96940019781c20bebb1e1509a43dcb27255dabbcd`

The Visual Studio solution is unchanged and can still be used to build the plugin with MSVC
and `Lib/minhook.x64.lib`; that gives a working .asi but a different binary. (The release
binary was built with MinGW; the MSVC build of these source changes hasn't been tested.)

GCC prints a few `-Wconversion-null` warnings from `memory.h` and `CreateThread(NULL, NULL, ...)`;
they're harmless.

## Checking a build

```sh
sha256sum dsound-asi-loader/dsound.dll build/BO3-Mod-Check-Patch.asi
```

Both should match the hashes above, and the files in the release zip.
