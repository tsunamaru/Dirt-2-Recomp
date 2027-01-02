# DiRT 2 Recompiled

Static recompilation of Colin McRae: DiRT 2 (PC, v1.1, `dirt2_game.exe`) from 32-bit x86 to portable C, compiled natively for ARM64 Apple platforms (iOS first, then macOS, tvOS, visionOS) and anything else with a C compiler.

The game's own code is lifted mechanically. Windows, DirectX, OpenAL, Bink and Games for Windows Live imports are replaced with host implementations:

| Original | Replacement |
|---|---|
| Direct3D 11 (Apple) | DXMT → Metal |
| Direct3D 11 (Switch / Android) | DXVK → Vulkan (NVK on Switch; device driver on Android) |
| Direct3D 11 / 9 (Windows) | The system's own Direct3D |
| Direct3D 11 / 9 (Linux) | DXVK → Vulkan (the system's driver) |
| Direct3D 9 (Apple fallback) | DXVK (d3d9) → Vulkan → MoltenVK → Metal |
| OpenAL / Rapture3D | OpenAL Soft, with the game in its Rapture3D mode (not on Switch) |
| XInput / DirectInput | SDL3 gamepad, keyboard fallback, and automatic touch controller |
| Win32 window and messages | SDL3 |
| Bink 1 video | FFmpeg `bink` / `binkaudio` |
| GFWL (`xlive.dll`) | Offline profile, and LAN play over the port's own UDP/TCP link |
| Winsock | Reports the network as down (it only served online services that are gone, and the in-game ads, which the port never starts) |

No game data or executable is included. You need your own copy of the game.

On iOS and Android, an on-screen controller appears when no gamepad, physical keyboard or mouse is connected. It follows RPCSX-iOS's bottom-corner layout: D-pad and left stick on the left, face buttons and right stick on the right, shoulders above each cluster, and Back/Start at the bottom center. Multiple fingers can steer, accelerate and press buttons together. Connecting a physical input device hides it; disconnecting restores it. Touches reset on focus loss, backgrounding, window resizing and safe-area changes. The overlay is compiled out on macOS and Switch. Shared SDL input/layout code feeds both the D3D9 and D3D11 renderers. Android supplies keyboard/mouse detection through InputManager because SDL 3.4 does not enumerate those devices there.

Touch-input regression tests run without a display or GPU:

```sh
cmake -S tests/input -B build/touch-tests -G Ninja -DSDL3_INCLUDE_DIR="$PWD/build/deps/macos/include"
cmake --build build/touch-tests
ctest --test-dir build/touch-tests --output-on-failure
```

## Layout

```
tools/recomp/   host-side recompiler (PE loader, analysis, C code generator)
runtime/        guest CPU context, memory, dispatch, SEH, threads
shims/          per-DLL import implementations
platform/       SDL3 host and per-platform glue (platform/apple)
generated/      recompiler output (not committed)
```

Android build and installation instructions: [docs/ANDROID.md](docs/ANDROID.md).
Windows x86_64 build instructions: [docs/WINDOWS.md](docs/WINDOWS.md).
Linux x86_64 build instructions: [docs/LINUX.md](docs/LINUX.md).

## Build and install (macOS and iOS)

You need:

- **A Mac with Apple silicon**, and **Xcode 26 or later** (with the iOS SDK for iOS builds). Run Xcode once so it installs its components.
- **Build tools from Homebrew:**

  ```bash
  brew install cmake ninja meson glslang pkg-config
  ```

  These are build tools only: every library the game uses is built from pinned sources by the scripts below. Python 3 comes with macOS.
- **Your own copy of the game:** Colin McRae: DiRT 2, PC version 1.1 (the Steam release), meaning the folder that contains `dirt2_game.exe`. It is never copied into the repository.
- **For iOS:** an Apple developer account (team), and an iPhone or iPad with Developer Mode on, connected by cable.

### 1. Get the sources

```bash
git clone --recurse-submodules <repository url> Dirt2
cd Dirt2
```

The folder name `Dirt2` is used in the commands below.

### 2. Build the libraries (once; about 30–60 minutes)

Each script builds for the platforms you list, into its own folder under `build/`:

```bash
tools/scripts/build_deps.sh macos iphoneos       # SDL3, OpenAL Soft, Ogg/Vorbis, FFmpeg (Bink)
tools/scripts/build_graphics.sh macos iphoneos   # MoltenVK and DXVK (the DX9 path)
tools/scripts/build_llvm.sh macos iphoneos       # LLVM 15 for DXMT's shader translator
tools/scripts/build_dxmt.sh macos iphoneos       # DXMT (the DX11 path)
```

Leave out `iphoneos` if you only want the Mac build.

### 3. Recompile the game (about 5 minutes)

```bash
cmake --preset macos-arm64
cmake --build build/macos-arm64 --target recomp
./build/macos-arm64/tools/recomp/recomp lift "<game folder>/dirt2_game.exe" --out generated \
    --entries tools/recomp/config/entries.txt --hooks tools/recomp/config/hooks.txt \
    --hot tools/recomp/config/hot.txt --include-dead
```

This writes the game's code as C into `generated/`, which is never committed. Rerun it only when the recompiler or its config changes.

### 4. macOS: build and play

```bash
cmake --preset macos-arm64
cmake --build build/macos-arm64
./build/macos-arm64/dirt2 --game "<game folder>"
```

- **Renderer:** DX11 (DXMT on Metal) is the default on macOS and iOS. Run with `DIRT2_RENDERER=dx9` to use the DX9 path (DXVK on MoltenVK).
- **Crowd detail:** Ultra is not offered on Apple GPUs before the M3 and A17 Pro, and a saved Ultra becomes High. They have no hardware for the mesh shaders that DXMT builds its tessellation from, and it cost an M1 Max more than half its frame rate for slightly rounder people. Run with `DIRT2_CROWD_ULTRA=1` to have it anyway.
- **Frame rate in the Metal HUD:** with `MTL_HUD_ENABLED=1` on macOS 27, the HUD also shows **Game FPS**, the rate the game runs at. The HUD's own FPS is about frames that reach the screen, so without VSync it reads lower.
- **Saves and settings:** these go to `~/Library/Application Support/Dirt2Recomp`.
- **A shareable build:** `tools/scripts/package_macos.sh` writes `build/package/macos/DiRT2-macOS.zip` with `DiRT2.app`, without game data. Without `--game`, the app looks for a **Dirt 2** folder next to itself, then the folder chosen last time, then asks for it.

### 5. iOS: build, sign, install

```bash
cmake --preset ios -DDIRT2_GAME_DIR="<game folder>"   # the app icon comes from the game's dirt2.ico
cmake --build build/ios
DIRT2_TEAM=<your team id> DIRT2_BUNDLE_ID=<your bundle id> tools/scripts/package_ios.sh device
# or: tools/scripts/package_ios.sh unsigned   -> build/package/iphoneos/DiRT2-iOS-unsigned.ipa
```

- **Signing:** `package_ios.sh` signs the app with a provisioning profile that grants the entitlements the game needs: the 4 GB address space, the increased memory limit, and iCloud for save sync. If no such profile is installed, it asks Xcode to create one; the device must be registered to your team.
- **Using your own bundle id:** change the iCloud container from `iCloud.com.daniilvinogradov.dirt2recomp` to `iCloud.<your bundle id>` in two places, `platform/apple/dirt2.entitlements` and `platform/apple/cloud_saves.mm`.

Install it on the connected device:

```bash
xcrun devicectl list devices
xcrun devicectl device install app --device <device id> build/ios/dirt2.app
```

**Copy the game data once.** In Finder, select the device, open the **Files** tab, and drag the game folder (the one with `dirt2_game.exe`) onto **DiRT 2**. On the device itself, the Files app shows the same folder under **On My iPhone** / **On My iPad**. After that, launch DiRT 2 from the home screen. A controller is recommended.

### PlayStation button icons (optional)

The PC version only has Xbox button icons. If you have a copy of the PS3 disc, the build can take the PlayStation ones from it. Put the disc folder (the one with `PS3_GAME` in it) at `BLES00673` in the repository, or give its location when you configure:

```bash
cmake --preset <preset> -DDIRT2_PS3_DIR="<PS3 disc folder>"
```

The game shows them when the first controller is a PlayStation one as it starts. `DIRT2_BUTTON_ICONS=playstation` or `DIRT2_BUTTON_ICONS=xbox` decides instead.

- **Platforms:** Windows, macOS, iOS and Android; so far only checked on Windows. The Switch builds ignore the option.
- **Don't share such a build:** the icons are game data. To build without them again, configure with `-DDIRT2_PS3_DIR=` and rebuild.

### Playing on the keyboard (macOS)

A macOS build shows keyboard icons while no controller is connected. If you connect one after your profile has loaded, choose its preset under **Options → Controls → Choose preset**: the game links controllers only when it loads the profile. Reconnecting one works without that.

### Shadow, ground cover and LOD distance

**Options → Graphics**, in the motorhome and in the pause menu, has three rows the original doesn't have, under **Render options**. They multiply the game's own distances, beyond what its Ultra preset offers.

| | 1x (vanilla) | 2x | 4x | 8x | 16x |
|---|---|---|---|---|---|
| **Shadow distance:** shadows end at | 80 m | 160 m | 320 m | 640 m | 1280 m |
| **Shadow distance:** they start to fade at | 27 m | 43 m | 75 m | 139 m | 267 m |
| **Ground cover distance:** plants | 45 m | 90 m | 180 m | 360 m | 720 m |
| **Ground cover distance:** grass, by track | 100–250 m | 200–500 m | 400–1000 m | 800–2000 m | 1600–4000 m |
| **LOD distance:** full detail of a typical object or tree | 43 m | 86 m | 172 m | 344 m | 688 m |
| **LOD distance:** it disappears at | 400–500 m | 800–1000 m | 1600–2000 m | 3200–4000 m | 6400–8000 m |
| **LOD distance:** best model of the opponents' cars | 50 m | 100 m | 200 m | 400 m | 800 m |

- **Shadow distance** works once you leave the menu; after a change during a race, some distant trees get theirs only on the next track. The shadow map grows with the distance, so shadows stay as sharp up to 8x and are half as sharp at 16x. With **Shadows** on High it takes 128 MB of graphics memory at 4x and 512 MB from 8x on. It grows less with DX9 and on phones and the Switch, so shadows there get coarser earlier.
- **Ground cover distance** counts from the next track on, and needs **Ground cover** switched on. Like in the original it fades in over the distance. One view has room for 50,000 pieces of grass: in a few very open places (Morocco, China) grass therefore ends earlier at 8x and 16x, also with a fade. How far it can be seen at all depends on the track, so 8x and 16x often look the same.
- With **DX9**, a game started at 1x keeps the original's room for 10,000 pieces. Restart it after raising the ground cover distance.
- **LOD distance** (level of detail) counts from the next track on. It covers objects, trees, cars and the detail of the track itself, and things too small to be drawn. The 1x values are those with **Objects**, **Trees** and **Distant vehicles** on Ultra; lower settings start closer. From 4x on it often looks the same. What a track hides on purpose, such as the next valley, stays hidden.
- **LOD distance** at 16x costs about 0.1 to 0.3 ms a frame with DX11 and 1.6 ms with DX9 (RTX 3090 Ti, 3840x2160).
- The presets leave the three rows as they are.

### Unlock code (for testing)

Press **up, up, down, down, left, right, left, right, B, A** on the D-pad and buttons of the first controller (circle, then cross on a PlayStation one), or the arrow keys, Esc and Enter without a controller. The sound of buying a car confirms it. All events and locations open, and you own every car with its top upgrade, plus nearly all liveries.

- It takes effect in the motorhome. Entered anywhere else, such as on the tour map, it waits until you are back there.
- Don't enter it while looking at cars for sale: that list still offers cars you own by then, and charges for them.
- The game doesn't save right away: it does after your next race. There is no way back in that profile, so keep a copy of the save if you want one.
- Money, level and event results stay as they are.

### Multiplayer on a local network

In the motorhome choose **Multiplayer**, then **Local network**: one player creates a game, the others find it with a quick or custom match. It works between copies of this port on Windows and macOS, not with the original game. **Online** stays closed: the services behind it are gone.

- **Firewall:** the first copy on a computer uses port 50010, UDP and TCP; further copies on the same computer use the next ones, up to 50013. Allow `dirt2` in the firewall of each computer. macOS also asks once whether DiRT 2 may find devices on the local network.
- **Security:** traffic is not encrypted or checked, unlike the original's. Play on networks you trust.
- **Game files:** the game compares about 60 of its data files with the originals before a network race. A copy with a modified one loses the connection right after loading; `dirt2.log` names the file. What the port patches itself does not count.
- **Text chat:** in the lobby press Ctrl (X on a controller, square on a PlayStation one), type on the keyboard and send with Enter. The game leaves out characters its font lacks, such as Cyrillic. Voice chat is not available.
- **Racing alone against another computer (for testing):** with `DIRT2_AUTOPILOT=1` the game's AI drives that copy's car from the start signal on, as well as it can on the highest difficulty. This works in career races and time trials too. The menus still need a player.
- **iOS, Android and Switch:** not supported yet. Finding games on iOS needs a permission from Apple (multicast networking).

### Prebuilt binaries (GitHub Actions)

`.github/workflows/build.yml` builds macOS, iOS, Android, Switch and Switch 2 on demand through **Actions → Build → Run workflow**.

- `DiRT2-macOS.zip`: the app, ad hoc signed. Right-click it and choose **Open** the first time.
- `DiRT2-iOS-unsigned.ipa`: unsigned. Sign it with your own team, using a profile that grants the entitlements in `platform/apple/dirt2.entitlements`: the 4 GB address space and the increased memory limit (iCloud is optional).
- `DiRT2-android-arm64-debug.apk`: Android ARM64 development build.
- `DiRT2-switch.zip` contains the Switch release using DX11/DXVK/NVK.
- `DiRT2-switch2.zip` contains the Switch 2 performance release using DX11/DXVK/OunceVK.

Both release NROs appear as **Dirt 2** by **XITRIX**. They ignore SD card
debug configuration and have profiling, HUD, GPU capture and startup
watchdog disabled. CI verifies the packaged NRO before publishing it.

The game files aren't in this repository. CI takes `dirt2_game.exe` (v1.1; the job checks its SHA-256) and `dirt2.ico` from a **private repository** of your own:

1. Create a private repository containing just those two files (any folder layout). The workflow defaults to `XITRIX/Dirt2-_recomp_private_repo`; for another name set the variable `DIRT2_GAME_REPO` (step 4).
2. Create a key pair:

   ```bash
   ssh-keygen -t ed25519 -N "" -f dirt2_game_key
   ```

3. In the private repository, open **Settings → Deploy keys**, add `dirt2_game_key.pub`, and leave **Allow write access** off.
4. In this repository, open **Settings → Secrets and variables → Actions**:
   - add the secret `DIRT2_GAME_DEPLOY_KEY` with the contents of `dirt2_game_key` (the private half);
   - if your private repository has another name, add the variable `DIRT2_GAME_REPO` (`owner/name`).

Alternatively, set the secret `DIRT2_GAME_URL` to a downloadable zip with the same two files.

A preparation job builds the host recompiler once and lifts the game once for all five platforms. A second preparation job builds LLVM's macOS libraries/`llvm-tblgen` and MoltenVK's shared external libraries once for the Apple jobs. These inputs are passed between runners as short-lived tar artifacts, preserving executable permissions and hidden build stamps. The original game executable and playable data are never included in these artifacts.

Each platform has an exact dependency cache keyed by its runner/toolchain, submodule revisions, scripts and patches, plus a separate rolling compiler cache. Libraries are saved before compiling the game, and compiler caches are saved even on game compilation failure. Android uses the pinned NDK on a macOS runner; Switch uses the pinned ARM64 NVK SDK container on an ARM64 Linux runner. The Switch 2 job uses a pinned devkitA64 image and verifies the Ounce SDK download by SHA-256. No device deployment runs in CI.

Additional artifacts are `DiRT2-Android` (development-signed APK) and the homebrew ZIPs `DiRT2-Switch` and `DiRT2-Switch2`. The Android development key is generated per clean runner, so these APKs are build/test artifacts rather than a stable signed update channel. The first run builds the libraries; later runs use the caches. Shader warm-up data (`build/pipelines`) is game-derived and not in CI, so CI builds compile shaders on first sight.

### Troubleshooting

- **"Device is not able to fulfill the requested usage assertion" during install:** the device is locked or asleep. Unlock it, keep it connected, and retry.
- **Logs:**
  - macOS: `~/Library/Application Support/Dirt2Recomp/dirt2.log`.
  - iOS: copy the log off the device with

    ```bash
    xcrun devicectl device copy from --device <device id> --domain-type appDataContainer --domain-identifier <bundle id> --source "Library/Application Support/Dirt2Recomp/dirt2.log" --destination dirt2.log
    ```
  - The previous run's log is kept as `dirt2.prev.log`.
- **More detail:** [HANDOVER.md](HANDOVER.md) covers the build system, shader warm-up data, pitfalls and the debugging switches.

## Nintendo Switch 2 (homebrew)

An isolated libounce/OunceVK build and Windows build helper are available.
See [the Switch 2 build instructions](docs/SWITCH2.md). Saves/settings remain
under `sdmc:/switch/dirt2`. Use the local `performance` build for hardware profiling.

## Nintendo Switch (homebrew)

The primary Switch renderer is **DX11 → DXVK → Mesa NVK**. Hardware testing
shows clean graphics; performance remains below the 30 FPS target (about20 FPS
in menus and11–13 FPS in races at0.75x/low settings in the latest user test).
D3D9/deko3d remains available as a fallback. See [docs/SWITCH.md](docs/SWITCH.md).

Prepare devkitPro, the generated game code from step3, and the normal Switch
SDL/audio dependencies, then build the isolated NVK SDK and renderer:

```bash
tools/scripts/build_deps.sh switch
bash tools/scripts/build_switch_dx11.sh
# Once the dependencies are ready:
cmake --preset switch
CCACHE_DISABLE=1 cmake --build --preset switch
tools/scripts/package_switch.sh
```

Extract `build/package/switch/DiRT2-switch.zip` onto the SD card and keep game
assets at `sdmc:/switch/dirt2/Dirt 2`. Launch **DiRT 2** through title takeover
(hold R while opening an installed game). The DX11 executable/settings/logs
retain `sdmc:/switch/dirt2-dx11` for compatibility with earlier installations.
Saves are shared with `sdmc:/switch/dirt2`. The0.5x option is640×360;1x is1280×720.

For the retained DX9/deko3d backend, use `cmake --preset switch-deko`,
`cmake --build --preset switch-deko` and
`tools/scripts/package_switch_deko.sh build/switch-deko build/package/switch-deko`.
It uses the existing offline DX9 shader pack and the original system SDK.

## The recompiler on its own

```bash
./build/macos-arm64/tools/recomp/recomp analyze "<game folder>/dirt2_game.exe" --out generated
```

`generated/analysis.md` summarises function discovery, coverage, jump tables, the instruction mix and the import call sites. `generated/functions.csv` lists every function.

Debugging aids:

- `recomp disasm <exe> <hex addr> [count]` prints decoded instructions and their flow classification.
- `RECOMP_PROBE=addr,addr` prints the blocks around given addresses after analysis.
- `RECOMP_NO_GAPSCAN=1` restricts discovery to code that is actually referenced.

## Status

See [docs/STATUS.md](docs/STATUS.md).
