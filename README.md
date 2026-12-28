# DeusExHumanRevolutioniOS

**Deus Ex: Human Revolution, Director's Cut for Xbox 360, statically recompiled to native ARM64 for iOS with direct Metal rendering.**

ReXGlue translates the game's executable. The app reads the levels, movies and sound from the player's own two disc images and changes discs by itself. This repository contains the build scripts, host code and patches. Keep the images, generated sources, compiled app, signing material and shader recordings private.

## Contents

[Status](#status) · [Two discs](#two-discs) · [How it works](#how-it-works) · [What you need](#what-you-need) · [Build](#build) · [Install and run](#install-and-run) · [Controls](#controls-hud-and-settings) · [Performance](#performance) · [Technical notes](#technical-notes) · [Repository layout](#repository-layout) · [License](#license)

## Status

| Area | Observed behavior |
| --- | --- |
| macOS | Title, menus, a new game, the opening scene with its dialogue, and the first room. **Continue** after a relaunch, and a save made in the pause menu loaded after a relaunch. 56 areas from every part of the story and The Missing Link opened by command and played for about 25 seconds each, without a crash |
| Discs | The hashes of both executables verified. The app changed from Disc 1 to Disc 2 and back while playing |

The game is also in [Xenith](https://github.com/ibuhs/Xenith), one app for all of these ports.

### Known issues

- On the iPhone the game sometimes starts into play with a black screen. In scripted starts on an iPhone Duo, the first room was drawn in all 15 short runs and stayed black in one of three longer ones. The cause is not known; starting the game again has shown the picture.
- Areas were opened by command, with a pistol and the starting equipment. No mission has been played from start to finish in testing.

## How it works

```mermaid
flowchart LR
  ISO[Two disc images] --> V[Verify and stage]
  V --> X[default.xex]
  X --> R[ReXGlue] --> C[C++] --> A[ARM64 app]
  ISO --> A
  A --> M[XeniOS Metal renderer]
```

| Component | Role |
| --- | --- |
| CPU | ReXGlue 0.13.1 translates PowerPC functions ahead of time |
| GPU | The Metal driver translates Xbox 360 shaders and records pipelines |
| System | The patched runtime handles guest memory, files and input. RemoteIO plays sound on iOS |

## What you need

Use an Apple Silicon Mac with Xcode, the iPhoneOS SDK, CMake 3.25 or later, Ninja, Python 3, the ReXGlue 0.13.1 ARM64 SDK, MoltenVK and a Release Ninja build of XeniOS. The Metal driver requires iOS 26 or later. Use your own development signing identity and provisioning profile.

### Verified disc revision

| Title ID | Version | Disc | Media ID |
| --- | --- | --- | --- |
| 535107FA | 0.0.0.23 | 1 of 2 | 7BBEB936 |
| 535107FA | 0.0.0.23 | 2 of 2 | 7C4137BE |

[disc-manifest.json](disc-manifest.json) pins the hashes of both executables. They hold the same program under different headers, so one build runs either disc.

## Build

Run from the project root. Use a private working directory under `local/`.

### 1. Translate the game code

```sh
rexglue_sdk='/path/to/extracted/rexglue-sdk'
iso='/path/to/Deus Ex Human Revolution.iso'
python3 stage.py "$iso"
(cd local && "$rexglue_sdk/bin/rexglue" codegen deusexhr_manifest.toml)
```

`stage.py` verifies the disc and extracts `default.xex`. Codegen translates about 91,700 functions.

### 2. Build the iOS runtime

The released ReXGlue 0.13.1 libraries target macOS, so the runtime is built from source with the [runtime patches](runtime-patches) applied. Set `moltenvk_ios` to the full path of `static/MoltenVK.xcframework/ios-arm64/libMoltenVK.a` in the MoltenVK package.

```sh
git clone --branch v0.13.1 --recurse-submodules \
  https://github.com/rexglue/rexglue-sdk.git local/rexglue-source
for patch in runtime-patches/*.patch; do
  git -C local/rexglue-source apply "$PWD/$patch" || exit 1
done
moltenvk_ios='/path/to/ios-arm64/libMoltenVK.a'
ios_sdk=$(xcrun --sdk iphoneos --show-sdk-path)
cmake -S local/rexglue-source -B local/rexglue-source/out/build/ios-arm64 -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_MACOSX_BUNDLE=OFF \
  -DCMAKE_BUILD_TYPE=Release -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF \
  -DIconv_IS_BUILT_IN=OFF -DIconv_LIBRARY="$ios_sdk/usr/lib/libiconv.tbd" \
  -DREXGLUE_IOS_MOLTENVK_LIBRARY="$moltenvk_ios"
cmake --build local/rexglue-source/out/build/ios-arm64 --parallel 8 --target \
  rexapp rexxam rexxbdm rexfilesystem rexapu rexhid rexui rexgpu-xenos-vulkan \
  rexapu-sdl3 rexhid-sdl3 rexui-sdl3
```

The app expects the finished `.dylib` files in `local/rexglue-source/out/ios-arm64`.

### 3. Build the Metal driver

Build XeniOS for iOS first. The driver applies the [renderer patches](metal-driver/patches) to local copies of the affected source files. When Xcode has replaced the SDK version the XeniOS build was configured with, the scripts use the installed SDK.

```sh
XENIOS_SOURCE='/path/to/XeniOS' \
XENIOS_BUILD='/path/to/XeniOS/ios-release-build' \
REXGLUE_SDK="$rexglue_sdk" \
  metal-driver/build-ios.sh
```

The result is `local/xenios-gpu/ios/librexgpu-xenos-metal.dylib`.

### 4. Build the app

```sh
cmake -S ios-app -B local/build-ios -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_BUILD_TYPE=Release -DREXGLUE_RECOMP_OPTIMIZATION=O1 \
  -DREXGLUE_SDK="$rexglue_sdk" -DREXGLUE_IOS_SOURCE="$PWD/local/rexglue-source" \
  -DDEUSEXHR_METAL_DRIVER="$PWD/local/xenios-gpu/ios/librexgpu-xenos-metal.dylib"
cmake --build local/build-ios --parallel 8
```

Place your own recorded `535107FA.xsh` and `535107FA.metal.xpso` in `local/shader-store/` before configuring to bundle them. Without recordings the app builds each pipeline on first use. See [Shader compilation](#shader-compilation).

### Windowed macOS build for testing

Build XeniOS for macOS with Ninja and LTO disabled. Set `XENIOS_SOURCE` and `XENIOS_BUILD` to the source and Mac build directories, respectively.

```sh
REXGLUE_SDK="$rexglue_sdk" sh metal-driver/build-mac.sh
cmake -S local -B local/build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DREXGLUE_RECOMP_OPTIMIZATION=O1 \
  -Drexglue_DIR="$rexglue_sdk/lib/cmake/rexglue"
cmake --build local/build-mac --parallel 8
cp local/xenios-gpu/librexgpu-xenos-metal.dylib local/build-mac/
local/build-mac/deusexhr --app.root="$PWD/local/mac-run" --title.game_root="$iso" \
  --gpu.driver=metal --apu.mute=true --ui.fullscreen=false --hid.shared_pads=true --kernel.headless=true
```

`DEUSEXHR_INPUT=<file>` attaches a scripted gamepad that plays the commands written to that file ([input_script.cpp](mac-app/input_script.cpp)). The Mac build also accepts test commands there ([test_commands.cpp](mac-app/test_commands.cpp)).

## Install and run

Sign the libraries in `local/build-ios/deusexhr.app/Frameworks` first. Embed a development profile for `org.deusexhrrecomp.ios` and sign the app with matching entitlements. Install the signed app on the provisioned device. Use Finder file sharing to put both discs in the app's Documents folder, with these names:

| File | Disc |
| --- | --- |
| `Deus Ex Human Revolution.iso` | Disc 1 |
| `Deus Ex Human Revolution Disc 2.iso` | Disc 2 |

## Two discs

Disc 1 holds the prologue at Sarif Industries, The Missing Link, Panchaea and the Omega Ranch. Disc 2 holds Detroit, the FEMA facility, Shanghai, Tai Yong Medical and Picus. The game asks for the other disc when a map needs it. The app then opens the other image and reports the disc as inserted. On macOS both directions worked: from the prologue to Detroit, and from Picus to the Omega Ranch.

## Controls, HUD and settings

Use a gamepad or the touch controls. Press Start at the title. Opening films are skipped with Start, then A.

| Control | Action |
| --- | --- |
| Left stick | Move |
| Right stick | Look |
| RT | Fire |
| Start | Pause menu |

The overlay includes a movable control layout, Fit and Fill modes, frame rate, memory and thermal status.

In Settings, **Background shader compilation** takes effect after fully closing and reopening the game. It defaults to off. Turning it on can reduce pauses when new effects appear, but some draws still have to wait and effects can briefly look wrong. Both modes prebuild recorded pipelines at launch.

## Performance

The game caps itself at 30 frames per second in play and in menus.

On an Apple Silicon Mac a street in Detroit ran at 30.0 FPS with the GPU 10% busy, three windows of 300 frames in a row with no frame above 41 ms. The app used 2.4 GB of memory in play after **Continue**, and up to 3.4 GB after 13 areas in one session with a larger recording.

A shader that has not been recorded is built on first use. The recording for this port covers 10,583 pipelines from 56 areas. A first start that built all of them took 190 seconds on a Mac that was busy with other builds. With them already built once, the Mac prepared them in 3.3 to 4.4 seconds at launch.

## Technical notes

The [manifest](deusexhr_manifest.toml) claims five stretches of shader text that look like code to the generator, makes the sound library's file flags atomic and translates `vexptefp` exactly. The game has no `setjmp`. The hooks are in [game_fixes.cpp](game_fixes.cpp).

### Blinking characters

On this renderer's default setting the GPU reads vertices straight from the game's memory. The game counts a buffer as free as soon as the console's command processor has passed it, and then writes the next frame's skinned vertices into it. The Mac's or phone's GPU draws later than that, so characters, or parts of them, blinked to flat gold shapes. This port turns the setting off (`shared_memory_zero_copy=false`), so every draw works on a copy taken when its command is read. In the first room on the Mac, up to 11 of 16 pictures were wrong before and none of 32 after. The copies take about 7% of the renderer's command thread and a buffer of 512 MB. A [renderer patch](metal-driver/patches/shared-memory-no-initial-copy.patch) leaves out a copy of the whole guest memory at startup, which lowered the memory used at the title on the Mac from 2.4 to 1.9 GB.

### One byte at the end of a buffer

Data packages arrive through a 1 MB buffer that all open files share. When one to three bytes were left in it, the reader handed over just those, and the package loader read a four-byte version from them before looking at the size. It took the mismatch for a damaged file and stopped the game, in 3 of 8 starts that chose **Continue** on the Mac. The reader now treats a buffer with less room than a package header as full, a case it already handles. In later sessions on the Mac the same situation, one byte left and a block of several hundred kilobytes waiting, came up three times, and play went on.

### Files that stay busy

The sound library, FMOD, keeps a streamed file's state in one word that two threads change with a load and a store. A change could be lost, and the file then stayed busy for good. The manifest replaces those stores with atomic ones. This follows from other games with the same library and was in place before the first run.

### Sound at the right speed

FMOD mixes into a short ring and polls the play position. In other games with this library, an audio device that asks for a lot of sound at once made that position jump a whole turn, and speech ran several times too slowly. The hook on `sub_82446970` therefore spaces the requests 5 ms apart. In this game the opening scene showed the same lines at the same seconds with and without the hook on the Mac, so it is a precaution for other audio devices.

### Disc changes

The runtime's `XamSwapDisc` only reports success. The hook on its wrapper `sub_824AA828` mounts the other image, points `game:` and `d:` at it and signals the event the game waits for.

### Waiting for the GPU

The Direct3D library in the game checks whether the GPU has caught up with `sub_821AE348` and calls it again at once while the answer is "not yet". The hook yields to other threads for the first millisecond of a wait and then sleeps 0.1 ms between checks. It was in place before the first run, so there is no measurement without it.

### Shader compilation

The app merges bundled recordings into its cache and displays **Preparing shaders** while Metal builds stored pipelines. A previously unseen shader can pause the game on first use. On macOS the recording is under `~/Library/Caches/rexgpu-xenos-metal/shaders/shareable/`. Use [the merge tool](tools/merge_shader_store.py) with only this title's recordings. Keep the files private because they contain game code. Recordings from many places repeat most pipelines in several variants; [general_shader_store.py](tools/general_shader_store.py) keeps the one of each that a first launch has to wait for.

### Leaving the app

On iOS the app asks the Metal driver to finish its work and stop (`RexMetalSetPaused`) when it loses the foreground, and resumes it on return. On the Mac the scripted gamepad makes the same call: after pauses of 5 s, 0.2 s, 0.1 s and 45 s in a Detroit street, play went on at 30.0 FPS.

### Runtime patches

| Patch | Purpose |
| --- | --- |
| [0001](runtime-patches/0001-darwin-vm-region.patch) | Memory region queries on Darwin |
| [0002](runtime-patches/0002-ios-runtime-build.patch) | Build the runtime libraries for iPhoneOS |
| [0003](runtime-patches/0003-ios-metal-presentation.patch) | Present through the UIKit window's Metal layer |
| [0004](runtime-patches/0004-ios-guest-memory.patch) | Guest memory backing on iOS |
| [0005](runtime-patches/0005-stream-large-disc-images.patch) | Read large disc images in chunks when a whole-file mapping fails |
| [0006](runtime-patches/0006-ios-gpu-timing.patch) | GPU timing for the HUD |
| [0007](runtime-patches/0007-sdl-display-pixel-density.patch) | Selectable output pixel density |
| [0008](runtime-patches/0008-integer-resolve-destinations.patch) | Correct integer-format render-target copies |
| [0009](runtime-patches/0009-readback-size-limit.patch) | `gpu.xenos.readback_resolve_max_kb` |
| [0010](runtime-patches/0010-idle-yield-sleep.patch) | Idle workers sleep instead of spinning |
| [0011](runtime-patches/0011-guest-memory-uploads-at-submission-start.patch) | `gpu.vulkan.upload_guest_memory_at_submission_start` |
| [0012](runtime-patches/0012-pause-gpu-while-inactive.patch) | Stop GPU work while the app is not active |
| [0013](runtime-patches/0013-resolve-to-texture.patch) | `gpu.xenos.resolve_to_texture` |
| [0014](runtime-patches/0014-no-placeholder-pipelines.patch) | No render-thread stalls for shader compilation |
| [0015](runtime-patches/0015-reset-gpu-ring-on-initialization.patch) | Reset both GPU ring positions when a ring is initialized again |
| [0016](runtime-patches/0016-memexport-readback-changed-words.patch) | Copy back only the words a shader export changed |
| [0017](runtime-patches/0017-stream-large-packages.patch) | Read large STFS packages in chunks when a whole-file mapping fails |

Patches 0008, 0009 and 0011–0016 apply to the Vulkan fallback. On Metal, the app calls `RexMetalSetPaused` when it loses foreground access.

## Repository layout

| Path | Contents |
| --- | --- |
| `ios-app/`, `ios-cpu/` | UIKit host, controls, audio and CPU build |
| `game_fixes.cpp` | Hooks into the game's code |
| `mac-app/` | Windowed test host and scripted SDL gamepad |
| `metal-driver/` | Renderer adapter, patches and build scripts |
| `tools/`, `templates/` | Disc verification, shader merging and registration template |
| `local/` | Ignored private build files |

## License

The runtime patches and registration template retain the [ReXGlue license](third-party/ReXGlue-LICENSE). The driver headers mirror XeniOS and Xenia interfaces and retain their [license notice](third-party/XeniOS-LICENSE). The game and its assets belong to their respective owners.
