# Windows x86_64

A native 64-bit build that draws through the system's own Direct3D: D3D11 by
default, D3D9 with `DIRT2_RENDERER=dx9`. No DXVK, MoltenVK or DXMT.

## What you need

- **LLVM Clang**, from `LLVM_ROOT` or `C:\Program Files\LLVM`.
- **MinGW-w64** (UCRT, posix threads, SEH) for headers and libraries, from
  `MINGW_ROOT` or `C:\ProgramData\mingw64\mingw64` (Chocolatey's `mingw`).
- **pkgconf** from MSYS2, in `MSYS2_ROOT` or `C:\tools\msys64`
  (`pacman -S mingw-w64-ucrt-x86_64-pkgconf`). CMake rejects the `pkg-config` that
  comes with Strawberry Perl.
- CMake 3.25+, Ninja, Git for Windows (Git Bash) and GNU make (Chocolatey's `make`).
- Your own copy of the game, PC version 1.1.

`platform/windows/toolchain.cmake` combines the compilers. Checked with LLVM 23.1.3
and MinGW-w64 GCC 16.2. Don't compile the game with GCC itself: for MinGW it points
several weak functions of one file at the first of them, so a missing import would
be reported under another import's name.

## Build

The libraries, once (about 4 minutes), into `build/deps/windows-x64`:

```powershell
& "C:\Program Files\Git\bin\bash.exe" tools/scripts/build_deps.sh windows-x64
```

The recompiler, and the game's code as C in `generated/`:

```powershell
cmake -S . -B build/windows-tools -G Ninja --toolchain platform/windows/toolchain.cmake -DDIRT2_TOOLS_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/windows-tools --target recomp
build/windows-tools/tools/recomp/recomp.exe lift "<game folder>/dirt2_game.exe" --out generated --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt --hot tools/recomp/config/hot.txt --include-dead
```

The game (about 3 minutes the first time):

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
```

For PlayStation button icons in the menus, see [README.md](../README.md#playstation-button-icons-optional).

`dirt2.exe` needs no DLLs beyond Windows' own; keep `gamecontrollerdb.txt` next to
it. It is over 1 GB because of its debug information: `llvm-strip` takes a copy down
to about 130 MB, but keep the original to read crash reports.

## Run

```powershell
build/windows-x64/dirt2.exe --game "<game folder>"
```

Without `--game` it uses a `Dirt 2` folder next to it, then the folder chosen last
time, then asks.

- **Saves, settings and logs:** `%LOCALAPPDATA%\Dirt2Recomp` (`DIRT2_DATA_DIR`
  overrides it). `dirt2.log` is this run, `dirt2.prev.log` the one before.
- **Profiles from the original game:** while the port has no profile, it looks in
  `Documents\My Games\DiRT2` at each start and offers to import what it finds: all
  profiles and the ghosts of the best laps, but not the graphics settings. It copies them;
  the original's files stay as they are. With several profiles, it asks which one the game
  should open. Saves that Games for Windows LIVE encrypted work too. `DIRT2_IMPORT_SAVES=0` never asks, for scripted runs.
- **Window:** borderless fullscreen; `DIRT2_WINDOWED=1` keeps a normal window. The
  resolution menu lists scales of the desktop's size, and Windows stretches the
  result to the window.

## Performance

At high frame rates the render thread is the limit, not the graphics card. What
keeps it fast, and is easy to undo by accident:

- **Registers are C locals** in lifted functions. They go back to the `X86` context
  only around calls (`sync_registers` in `fn_lifter.cpp`). Host code sees current
  registers when it is called, not at any other moment, a crash report included.
- **Guest memory** accesses are `volatile`, which is all x86 ordering needs on an x86
  host. Acquire/release, as on ARM64, forces every register out to memory around
  each access.
- **SSE instructions** become their own intrinsics (`lift_sse_x86.cpp`), which also
  gives the original's exact `rcpps`/`rsqrtps` results.
- **Calling convention:** everything that takes an `X86*` and can be reached from
  lifted code is `RECOMP_FN` (`preserve_none`). A shim without it does not compile.
- **Hot functions** (`tools/recomp/config/hot.txt`) share one source file.
- **Bridge:** object lookup without a lock (`ProxyBlock`), and Unmap copies only the part
  of a vertex or index buffer that the game wrote (`shims/d3d11/buffer_ranges.h`).
- **Locks** on hot paths come from `recomp/host_lock.h`; `std::mutex` is winpthreads',
  with several kernel calls per wake-up.

Compiler flags are not worth another try: `-O3`, `-Os`, AVX2 (`x86-64-v3`) and a higher
inline threshold for the hot file were all level or slower.

## Tests

`tests/windows` covers the host layer without the game or a display:

```powershell
cmake -S tests/windows -B build/windows-tests -G Ninja --toolchain ../../platform/windows/toolchain.cmake
cmake --build build/windows-tests
ctest --test-dir build/windows-tests --output-on-failure
```

## Differences from the other hosts

- **Guest memory** is a 4 GB reservation and commits are real. Memory the game
  reserved but never committed faults, where macOS reads zeroes.
- **Threads that run guest code** use `rt::start_host_thread`, whose stack is
  reserved: `pthread_create` from winpthreads commits all of it (64 MB each).
- **Files** open in binary mode. Paths are UTF-8 through the application manifest
  (`platform/windows/dirt2.manifest`), so every executable must include it.
- **Direct3D structs** come from the real Windows headers and can differ from the
  32-bit game's: `D3DADAPTER_IDENTIFIER9` has 4 bytes of tail padding on x64, which
  the system writes, unlike DXVK. Such structs need their own `Arg<>` in the bridge.
- **Country:** the game sees the user's own (`LOCALE_SABBREVCTRYNAME`), so "USA" gets
  American text and dates and its three start-screen speech lines. Elsewhere it is
  always "GBR", which has one line.
- **DXGI** is kept from managing the window (Alt+Enter, mode changes); the bridge
  answers `MakeWindowAssociation` and `ResizeTarget` itself.
- **Crash reports** go to `dirt2.log` with one `module+0xoffset` line per host frame.
  Name them with `llvm-symbolizer --relative-address --obj=<exe> 0x<offset>`.
  Without its data files the game stops itself on purpose, early on: `006A16AB`
  writes to address 1 when a protected file fails to open.
