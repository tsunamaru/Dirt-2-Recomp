# Linux x86_64

A native 64-bit build that draws through DXVK and the system's Vulkan driver: D3D11 by
default, D3D9 with `DIRT2_RENDERER=dx9`. No Wine.

## What you need

- **Clang 19 or later**, with LLD if possible (much faster linking). GCC is not supported:
  the lifted code uses Clang's `preserve_none` calling convention.
- CMake 3.25+, Ninja, Meson, glslang, pkg-config, curl, Perl (for `shasum`) and Python 3.
- The development packages of the window and sound systems. Only their headers are used: SDL3
  and OpenAL Soft load the libraries at run time, and use what the computer has.
- A Vulkan 1.3 driver to play.
- Your own copy of the game, PC version 1.1.

On Debian 13:

```bash
sudo apt install clang lld cmake ninja-build meson glslang-tools pkgconf curl git python3 libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libwayland-dev libxkbcommon-dev libegl-dev libdecor-0-dev libdbus-1-dev libudev-dev libasound2-dev libpulse-dev libpipewire-0.3-dev
```

Checked with Clang 22.1 on Debian 13 (KDE Plasma's Wayland session), with NVIDIA's driver
550.163.

## Build

The libraries, once (about 2 minutes), into `build/deps/linux-x64` and `build/dxvk/linux-x64`:

```bash
tools/scripts/build_deps.sh linux-x64
tools/scripts/build_graphics.sh linux-x64
```

The recompiler, and the game's code as C in `generated/`:

```bash
cmake -S . -B build/linux-tools -G Ninja -DDIRT2_TOOLS_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux-tools --target recomp
build/linux-tools/tools/recomp/recomp lift "<game folder>/dirt2_game.exe" --out generated \
    --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt \
    --hot tools/recomp/config/hot.txt --include-dead
```

The game (about 3 minutes the first time):

```bash
cmake --preset linux-x64
cmake --build --preset linux-x64
```

`dirt2` needs no libraries beyond the C and C++ runtimes and what a desktop has; keep
`gamecontrollerdb.txt` next to it. Most of its 530 MB is debug information: `strip` takes a
copy down to 80 MB, but keep the original to read crash reports.

## Run

```bash
build/linux-x64/dirt2 --game "<game folder>"
```

Without `--game` it uses a `Dirt 2` folder next to it, then the folder chosen last time, then
asks (the desktop's own folder dialog, or `zenity`).

- **Saves, settings and logs:** `~/.local/share/Dirt2Recomp`, or `Dirt2Recomp` in
  `$XDG_DATA_HOME` (`DIRT2_DATA_DIR` overrides both). `dirt2.log` is this run,
  `dirt2.prev.log` the one before, `dirt2_dxvk.log` DXVK's own.
- **Window:** borderless fullscreen; `DIRT2_WINDOWED=1` keeps a normal window.
- **Wayland or X11:** SDL3 chooses. In a Wayland session it takes Wayland only if the
  compositor has the `fifo-v1` protocol, otherwise X11 through XWayland, for speed (KWin 6.3
  has not got it). `SDL_VIDEO_DRIVER=wayland` or `x11` decides instead. The log tells which
  it was, `VK_KHR_wayland_surface` or `VK_KHR_xlib_surface`:

  ```bash
  grep -aoEm1 'VK_KHR_(wayland|xlib)_surface' ~/.local/share/Dirt2Recomp/dirt2.log
  ```
- **Driver's name:** typed into a dialog of `kdialog` or `zenity`. With neither installed the
  game keeps the name it suggests.
- **Without a display** (`SDL_VIDEO_DRIVER=offscreen`, for tests), NVIDIA's driver 550.163
  crashes as DXVK creates the swap chain. `DXVK_FILTER_DEVICE_NAME=llvmpipe` works there.

## Tests

```bash
cmake -S . -B build/linux-tests -G Ninja -DDIRT2_TOOLS_ONLY=ON -DDIRT2_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build/linux-tests
ctest --test-dir build/linux-tests -j8 --output-on-failure
```

## How it differs from the other hosts

- **Lifted code** is the same as on Windows x86_64, with its SSE intrinsics, calling
  convention and target table (`RECOMP_X64_DESKTOP`, `RECOMP_X86_HOST` in `x86.h`): what
  docs/WINDOWS.md says under Performance holds here too. Locks are the standard ones, which
  stay in user mode on Linux.
- **Guest memory** is one demand-zero mapping, as on macOS: memory the game reserved but never
  committed reads as zero, where Windows faults. 64 KB on both sides of the window are
  inaccessible, because lifted code on x86-64 adds small offsets without wrapping at 4 GB.
- **DXVK** is a patched copy of its own, `build/src/dxvk-linux`: the patches in
  `third_party/patches/dxvk`, then `dxvk-linux`. D3D9 and D3D11 are both in
  `libdxvk_linux.a`, linked into the executable, and call the SDL3 linked there.
- **Crash reports** in `dirt2.log` have one `dirt2(+0xoffset)` line per host frame. Name them
  with `llvm-symbolizer --obj=build/linux-x64/dirt2 0x<offset>`.
- **The window has no icon.**
