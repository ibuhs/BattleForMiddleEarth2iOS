# BattleForMiddleEarth2iOS

**The Lord of the Rings: The Battle for Middle-earth II for Xbox 360, statically recompiled to native ARM64 for iOS with direct Metal rendering.**

ReXGlue translates the game's executable. The app reads maps, movies and sound from the player's own disc image. This repository contains the build scripts, host code and patches. Keep the image, generated sources, compiled app, signing material and shader recordings private.

## Contents

[Status](#status) · [How it works](#how-it-works) · [What you need](#what-you-need) · [Build](#build) · [Install and run](#install-and-run) · [Controls](#controls-hud-and-settings) · [Performance](#performance) · [Technical notes](#technical-notes) · [Repository layout](#repository-layout) · [License](#license)

## Status

| Area | Observed behavior |
| --- | --- |
| iPhone Duo | First launch, under two minutes: the shader build, logos, menus, campaign map and the start of the Rivendell mission, without a crash |
| macOS | Title, menus, the tutorials and skirmishes. All 16 missions of the two campaigns and 17 skirmish maps opened and were drawn. A mission saved from the pause menu, and an autosave, loaded after a restart. The renderer paused for up to 45 seconds and resumed |
| Disc | The executable's hash verified |

### Known issues

- No mission has been played through from start to finish. On the Mac the missions and maps were opened with a test command and played by a scripted gamepad for under a minute each.
- The fix for the crash described in [A lost buffer mark](#a-lost-buffer-mark) was proven in a campaign mission of two and a half minutes. The longest skirmishes, about 8 minutes, ran before it.

## How it works

```mermaid
flowchart LR
  ISO[Disc image] --> V[Verify and stage]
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

| Title ID | Media ID | Version | Disc |
| --- | --- | --- | --- |
| 454107DF | 15EBA2C6 | 0.0.0.6 | 1 of 1 |

[disc-manifest.json](disc-manifest.json) pins the executable hash.

## Build

Run from the project root. Use a private working directory under `local/`.

### 1. Translate the game code

```sh
rexglue_sdk='/path/to/extracted/rexglue-sdk'
iso='/path/to/The Battle for Middle-earth II.iso'
python3 stage.py "$iso"
(cd local && "$rexglue_sdk/bin/rexglue" codegen bfme2_manifest.toml)
```

`stage.py` verifies the disc and extracts `default.xex`. Codegen translates about 42,500 functions.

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
  -DBFME2_METAL_DRIVER="$PWD/local/xenios-gpu/ios/librexgpu-xenos-metal.dylib"
cmake --build local/build-ios --parallel 8
```

Place your own recorded `454107DF.xsh` and `454107DF.metal.xpso` in `local/shader-store/` before configuring to bundle them. Without recordings the app builds each pipeline on first use. See [Shader compilation](#shader-compilation).

### Windowed macOS build for testing

Build XeniOS for macOS with Ninja and LTO disabled. Set `XENIOS_SOURCE` and `XENIOS_BUILD` to the source and Mac build directories, respectively.

```sh
REXGLUE_SDK="$rexglue_sdk" sh metal-driver/build-mac.sh
cmake -S local -B local/build-mac -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DREXGLUE_RECOMP_OPTIMIZATION=O1 \
  -Drexglue_DIR="$rexglue_sdk/lib/cmake/rexglue"
cmake --build local/build-mac --parallel 8
cp local/xenios-gpu/librexgpu-xenos-metal.dylib local/build-mac/
local/build-mac/bfme2 --app.root="$PWD/local/mac-run" --title.game_root="$iso" \
  --gpu.driver=metal --apu.mute=true --ui.fullscreen=false --hid.shared_pads=true --kernel.headless=true
```

`BFME2_INPUT=<file>` attaches a scripted gamepad that plays the commands written to that file ([input_script.cpp](mac-app/input_script.cpp)). The Mac build also accepts test commands there, such as `cmd map MAP WOR Rohan_CONSOLE` ([test_commands.cpp](mac-app/test_commands.cpp)).

## Install and run

Sign the libraries in `local/build-ios/bfme2.app/Frameworks` first. Embed a development profile for `org.bfme2recomp.ios` and sign the app with matching entitlements. Install the signed app on the provisioned device. Use Finder file sharing to put the disc in the app's Documents folder as `The Battle for Middle-earth II.iso`. Preserve the spaces.

## Controls, HUD and settings

Use a gamepad or the touch controls. The left stick moves the view and the right stick turns and zooms it. A selects what is under the cursor and gives it orders. Hold the right trigger for the command wheel: left and right choose a command of the selection, up and down choose another wheel, A carries it out. The fortress recruits builders and heroes there, and a builder puts up buildings. Start skips films and opens the pause menu with Save, Load and Options. The overlay includes a movable control layout, Fit and Fill modes, frame rate, memory and thermal status.

In Settings, **Background shader compilation** takes effect after fully closing and reopening the game. It defaults to off. Turning it on can reduce pauses when new effects appear, but some draws still have to wait and effects can briefly look wrong. Both modes prebuild recorded pipelines at launch.

## Performance

On the iPhone Duo, in a first launch of 1 minute 47 seconds on a cool phone (thermal state 0 throughout), the logos and the start ran at 58.8–60.0 FPS. The game itself is capped at 30 FPS: the menus and the campaign map ran at 30.2–30.4 FPS, the window in which the mission loaded at 27.5 FPS, and the three windows of 300 frames in the Rivendell mission at 30.0–30.1 FPS. In the mission the longest frame took 67 ms, 32 of 900 frames took longer than 50 ms and the GPU was 19–21% busy. Metal used at most 656 MB, with 2.7 GB left of the app's limit.

That launch built the 626 bundled pipelines in 3.3 seconds before the game started.

On an Apple Silicon Mac, muted, missions ran at 28.9–29.7 FPS and menus at 30.1–30.4 FPS. The GPU was at most 7% busy and the game used 1.0–1.5 GB.

## Technical notes

The [manifest](bfme2_manifest.toml) names the `setjmp` and `longjmp` functions and translates `vexptefp` exactly. It also lists the 598 cases of the function that handles the engine's messages, as the translator reads at most 512 cases of a table by itself. [game_fixes.cpp](game_fixes.cpp) holds the hooks into the game's code.

### A sound that never ends

The audio mixer (`sub_829CC760`) asks the decoder for samples without a pause until it has all it wants, and expects 512 samples from every XMA frame. The runtime's decoder holds back the end of a frame until the next one arrives, so the first sound on a decoder comes out one frame short. When nothing followed, the mixer asked for ever: it held a core, and all sound stopped. On the Mac this showed as one thread at 25–70% of a core and silence after some minutes of a skirmish. A hook in that loop starts the decoder once more and, when that gives nothing, adds the missing frame as silence.

### A lost buffer mark

The mixer thread (`sub_829D2690`) fills two buffers in turn. It hands a buffer to XAudio and then marks it as handed over. When XAudio plays the buffer before that mark is written, the mark replaces the one that says the buffer is free again, and the thread waits for ever. The game goes on queuing commands for its mixer, the 512 KB queue has no check for being full, and it runs over into the sound objects behind it: the game crashed after one to several minutes of a skirmish, each time in another place. Two hooks now write the mark before the hand-over and skip the late one.

To prove it, the late mark was put back with 40 ms between the two steps: the queue grew by about 14 KB a second in two copies of the game and both crashed after 114 seconds. With the hooks it stayed empty for the 150 seconds of the test.

### The frame limiter

The main loop holds the game to 30 frames a second by reading the clock and calling `Sleep(0)` until the 33 ms of a frame are over. That one call now sleeps for half a millisecond. The main thread went from 50–76% of a core to 12–15% in play on the Mac.

### Waiting for the GPU

The Direct3D library in the game checks whether the GPU has caught up (`sub_827ABFD0`) and calls the check again at once while the answer is "not yet". The hook yields to other threads for the first millisecond of a wait and then sleeps 0.1 ms between checks.

### The engine's semaphore

The engine's semaphore class (`sub_82ACAF10`, `sub_82ACB040`) hands a free place to whichever thread asks first, so a thread that has just given a place back can take it again before the one waiting for it. The hooks serve waiting threads in the order they came. NCAA Football 14 uses the same class and could start with a black screen without this.

### Shader compilation

The app merges bundled recordings into its cache and displays **Preparing shaders** while Metal builds stored pipelines. A previously unseen shader can pause the game on first use. The store used for the measurements holds 52 shaders and 626 pipelines, recorded on the Mac in the missions, the tutorials and skirmishes. On macOS the store is under `~/Library/Caches/rexgpu-xenos-metal/shaders/shareable/`. Use [the merge tool](tools/merge_shader_store.py) with only this title's recordings. Keep the files private because they contain game code.

### Opening any map

The engine takes the name of a map to open at its start, as the developers' `-file` option did. The Mac test build sets that name before the first frame, which skips the logos and the menus. This is how the missions and skirmish maps were checked and their shaders recorded. The phone build does not contain these commands.

### Occlusion queries

The renderer's faster setting (`--occlusion_query=fast`, its default on iOS) is kept. In the Rivendell mission on the Mac, 24 pictures of the same view changed as much from one to the next with it as with `strict` (a median of 473 and 553 of 518,400 pixels), so it adds no flicker there.

### Leaving the app

On iOS the app asks the Metal driver to finish its work and stop (`RexMetalSetPaused`) when it loses the foreground, and resumes it on return. On the Mac the pause was tested in a mission for 0.1 to 45 seconds, and the game went on each time. On the phone the GPU was idle when the app reached the background.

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
| `mac-app/` | Windowed test host and scripted SDL gamepad |
| `metal-driver/` | Renderer adapter, patches and build scripts |
| `tools/`, `templates/` | Disc verification, shader merging and registration template |
| `local/` | Ignored private build files |

## License

The runtime patches and registration template retain the [ReXGlue license](third-party/ReXGlue-LICENSE). The driver headers mirror XeniOS and Xenia interfaces and retain their [license notice](third-party/XeniOS-LICENSE). The game and its assets belong to their respective owners.
