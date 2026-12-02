# Ninja Gaiden Black on the Steam Frame

2026-12-02

This is the native Linux AArch64 build for the Steam Frame. It's the same game and the same Vulkan renderer as the other builds, cross-compiled from WSL with Zig against Valve's Steam Runtime ARM64 sysroot, and it runs flat as a Steam shortcut called `NGBFrame` under Steam Linux Runtime 4. The package has no game files in it. The launcher installs your retail USA disc image (title `5443000D`) on the Frame the first time it runs.

## What's in it

The Frame build sits behind `NGB_STEAM_FRAME`, which `tools/steam_frame/linux-arm64-frame.cmake` turns on. The x86-64 Linux, Windows, macOS and Android builds don't see any of it.

Most of the runtime already ran on Linux arm64, because Android is Linux arm64 too: the fault handler reads the arm64 signal frame, device registers are decoded from arm64 loads and stores, fibers switch with arm64 code and the guest's registers live in ordinary thread-locals off Android. So the Frame mostly needed build work:

- glslang 16 with HLSL, built static by `build.sh` the way the Android build does it. The sysroot's glslang is 12.0, which doesn't have `glslang_shader_set_entry_point`, and the runtime on the Frame doesn't ship it anyway.
- The GPU model uses xboxrecomp's small GLib stand-in (`shim/glib-lite`, as on Android). The sysroot's GLib is 2.66 and the renderer calls 2.68's `g_memdup2`. It also means one less library to find on the Frame.
- `-fsigned-char -ffp-contract=off`, so chars and float rounding match the x86 builds. clang fuses `a*b+c` into FMA on arm64 by default and the Xbox never did.
- The NV2A device check lets the Direct3D renderer start without the draw features it doesn't use, on Linux arm64 as it already did on Android and macOS. That's for Turnip on the Frame's Adreno.
- No build-tree runpath in the binary, and `validate_elf.py` now fails one that points outside the package.

One thing that bit me that isn't Frame-specific: `xboxrecomp/src/nv2a_vk/shim/hw/xbox/nv2a` is a git symlink. A Windows checkout writes it as a one-line text file, and a WSL build from that tree can't find `hw/xbox/nv2a/nv2a_regs.h`. CMake now puts the link in the build tree when the checkout's isn't a real directory. A normal Linux checkout skips that.

## Building without the disc

The lifted game code in `src/recomp/gen` comes from the disc, so until there's a disc nothing can run. What can be checked is everything else, and that's what `--compile-only` does. It writes a stand-in for the generated code into the build tree (`tools/steam_frame/make_compile_stubs.py`): a `recomp_funcs.h` shaped like the one `tools/recomp` writes, and weak empty bodies for the `sub_XXXXXXXX` names the hand-written code uses. Then it compiles every hand-written unit, links `NinjaGaidenBlack-frame-compile-stub` and stops. That binary can't run the game and never goes in a package.

From WSL:

```sh
cd /mnt/d/code/ngb-vr
NGB_FRAME_ZIG=/path/to/zig-0.16/zig tools/steam_frame/build.sh --compile-only
```

It needs Zig 0.16, CMake, Ninja, Python 3 and `llvm-readelf`. It downloads and checks the pinned sniper ARM64 sysroot and glslang 16.0.0, and builds under `~/build/ngb-frame`, not in the repo. Eight jobs by default, twelve with 16 GiB free; `NGB_FRAME_JOBS` overrides it.

On 2026-12-01 that compiled 163 hand-written and third-party units for arm64 (161 files; two of the arcade host's files compile once for Trilogy and once for Tomoe) and linked the stub. `validate_elf.py` on it:

```text
stub: AArch64, interp /lib/ld-linux-aarch64.so.1, GLIBC 2.30, GLIBCXX None, NEEDED libSDL2-2.0.so.0 libm.so.6 libc.so.6 libpthread.so.0 libdl.so.2: ok
```

Files it doesn't build: the Android-only ones (`android_*.c`, `touch_pad.c`), the Qt setup window (`src/setup`: no Qt in the sysroot, and nobody picks a disc in a window on the Frame), xboxrecomp's old OpenGL Direct3D backend (the Vulkan renderer replaces it, as on x86-64 Linux) and `win32_host.c`.

## When the disc arrives

`tools/pipeline.sh` is plain Python that writes portable C. Nothing in it looks at the host CPU, and its output already builds for macOS and Android arm64, so running it in WSL on x86-64 is fine for the Frame.

```sh
cd /mnt/d/code/ngb-vr
tools/pipeline.sh /path/to/NinjaGaidenBlack.iso
NGB_FRAME_ZIG=/path/to/zig-0.16/zig tools/steam_frame/build.sh
```

The first one unpacks the disc into `game_files/` and writes `src/recomp/gen/`, both ignored by git. The second builds `NinjaGaidenBlack` for arm64, checks it with `validate_elf.py` and writes a package to `~/build/ngb-frame/package/NGBFrame-<build-id>`: the executable, the launcher, licenses and `BUILD-METADATA.json`. No disc, no game files, no generated C.

## Installing and running

The Frame is shared between my projects, so I book it before an install. `frame.sh` books the Frame, refuses if another title is running, copies the package to `/home/steamos/devkit-game/NGBFrame` and makes the shortcut if it isn't there yet:

```sh
export FRAME_SESSION=ngb-frame
export FRAME_PURPOSE="<your session name>: NGB Frame install"
tools/steam_frame/frame.sh install ~/build/ngb-frame/package/NGBFrame-<build-id>
```

On the Frame, put the ISO somewhere Steam Linux Runtime 4 can read and write its absolute path as the only line of `~/.local/share/NGBFrame/disc-path.txt`. The launcher also takes `NGB_FRAME_DISC` or `~/Downloads/NinjaGaidenBlack.iso`. It hands the path to the game, which installs it to `~/.local/share/NGBFrame/game` on the first start without a file picker. Saves, settings, shaders and logs live in `~/.local/share/NGBFrame` too, so a new package doesn't touch them.

```sh
tools/steam_frame/frame.sh claim 15
tools/steam_frame/frame.sh start
tools/steam_frame/frame.sh stop      # only our own NinjaGaidenBlack
tools/steam_frame/frame.sh release
```

For an unattended run, write `~/.local/share/NGBFrame/diag.env` before `start`. The launcher sources it once and deletes it, so the next launch from the library is a normal one. What I use:

```sh
export NGB_NO_SETTINGS=1                                   # straight into the game
export NV2A_FPS_LOG=$HOME/.local/share/NGBFrame/fps.log    # [FPS] lines twice a second
export NV2A_CAPTURE=$HOME/.local/share/NGBFrame/cap/c      # a PPM every NV2A_CAPTURE_EVERY presents
export NV2A_CAPTURE_EVERY=300
export RECOMP_PAD_HOST=$HOME/.local/share/NGBFrame/pad.txt # append pad lines to drive it (AGENTS.md)
export NGB_D3D_STATS=1                                     # GPU time per frame in run.log
export NGB_FRAME_SECONDS=300                               # the run ends itself
```

`RECOMP_PAD_HOST` is the runtime's own virtual SDL pad, so no uinput device is needed.

## The release package

The GitHub release carries both titles in one zip, made from a flat and a VR package of the same clean commit:

```sh
tools/steam_frame/release/make_release.sh 0.1.0 <NGBFrame package> <NGBFrameVR package> <out dir>
```

Its `install-ngb-vr.sh` runs on the Frame, or from a computer with `--frame steamos@<host>`. It puts both in `~/Games/NinjaGaidenBlack` and adds `Ninja Gaiden Black` and `Ninja Gaiden Black VR` to the library as ordinary entries under Steam Linux Runtime 4, with no devkit tools. `--disc` writes the image's path to `~/.local/share/NGBFrame/disc-path.txt` (copying it there first when it's outside your home folder, or from a computer). The flat title installs the game files on its first start and the VR one reads them from there, so the flat one has to be started once first. The saves stay in `NGBFrame` and `NGBFrameVR`, the same folders the devkit titles use.

`NGB_FOLDER`, `NGB_NAME` and `NGB_DATA_HOME` give a test install its own folder, entry names and state (through an `XDG_DATA_HOME` launch option), so it can sit next to a real one and be removed with `--uninstall` and its data folder.

## On the Frame, 2026-12-01

The pipeline on the USA disc (title `5443000D`, `default.xbe` md5 `5544bbbe3f717c49b9428c6a84ef151c`) took 201 s in WSL, unpacking included: 6.0 GB of game files and 89 MB of generated C in 51 files. The package build after it took 110 s and the binary is 30 MB. `xboxrecomp/tools/xiso` doesn't read a .7z, so I pulled the .iso out first (Windows' own `tar.exe` reads 7z). WSL's Python had no pip or venv, so I made the venv with `--without-pip` and unpacked the capstone wheel from PyPI into it; the pipeline then skips its pip step.

The game's installer unpacked the 6.3 GB ISO on the Frame at first launch with no prompt, in about 15 s. Flat under Steam Linux Runtime 4, it ran the warnings, the boot movie, the title and the attract demo at 60 fps, with the movie at its own 30. Of 579 half-second windows, 500 were at 60 fps; the worst frame in each window had a median of 19.3 ms, 95th percentile 34.4 ms, and the 433 ms one was the first window after start. The Direct3D renderer's GPU time per frame was 0.2 ms on the title and 1.5 to 2.7 ms in the attract demo, with no waits for the GPU.

A second run drove the pad through New Game, the prologue and the Book of the Fiends into Chapter 1 and walked Ryu up the path by the waterfall. Those 85 s of play held 60 fps in 166 of 170 windows (the rest 58 to 61), worst frame per window median 18.8 ms, 95th percentile 21.6 ms, max 56 ms, and 1.0 to 1.35 ms of GPU per frame. The Book of the Fiends screen runs at 30, as it does on the Xbox.

Turnip (Mesa 27.0.0-devel, Adreno 750, Vulkan 1.4.363) has everything both renderers ask for, the NV2A ones included (`geometryShader`, `depthClamp`, `occlusionQueryPrecise`, `shaderClipDistance`, BC textures, push descriptors, custom border colours, dynamic rendering, synchronization2). The Frame's kernel (7.2.0) uses 4 KiB pages.

## What's left

- Physical controller verification for the flat title, and the remaining VR presentation rounds below.
- The arcade programs (NinjaTrilogy, NinjaTomoe) aren't in the package yet: run `tools/pipeline_trilogy.sh` and `tools/pipeline_trilogy.sh tomoe`, then build and ship them beside the game.

## VR bring-up

Updated 2026-12-01.

`NGB_VR` is off by default and only works with the Steam Frame Vulkan build. It adds the renderer-facing `ngb_vr_bridge` target and the standalone `NGBFrameVRProbe`. The bridge has no generated-game includes, so the probe can be built before the disc is available. The game also has a retained fixed-function stereo path through `ngb_vr_host`. It is packaged as the separate `NGBFrameVR` title.

From WSL, build a probe package without the disc:

```sh
NGB_FRAME_ZIG=/path/to/zig-0.16/zig tools/steam_frame/build.sh --vr-probe
```

The package lands under `~/build/ngb-frame/package/NGBFrameVRProbe-<build-id>`. This path reuses the pinned OpenXR SDK 1.1.63 loader, builds it for AArch64 and includes it beside the probe. The loader is used by the probe and VR game; the flat package has no loader dependency. The Frame runtime must offer `XR_KHR_vulkan_enable` and `XR_KHR_vulkan_enable2`; the first supplies the runtime's required Vulkan extension lists and the second creates the Vulkan device and session. `tools/steam_frame/build.sh --vr` enables `NGB_VR` for a Frame game build too; with generated game code present it packages the game, probe and loader together.

Install the package and launch its Steam shortcut so SteamVR gives it the OpenXR session. The helper has a separate booking identity for the probe:

```sh
export FRAME_PURPOSE="<your session name>: NGB VR probe"
export FRAME_SESSION=ngb-vr-probe
tools/steam_frame/frame.sh probe-install ~/build/ngb-frame/package/NGBFrameVRProbe-<build-id>
tools/steam_frame/frame.sh probe-claim 15
tools/steam_frame/frame.sh probe-start
tools/steam_frame/frame.sh probe-stop
tools/steam_frame/frame.sh probe-release
```

The probe runs for 30 seconds by default. Its command line accepts `--seconds N` for 1 to 3600 seconds; the helper-created Steam shortcut uses the default. Right A on the Frame controller exits early. Startup requires the Frame controller profile extension and its right A click binding, and reports an error if either is missing. The run returns failure if it never begins an XR frame or doesn't finish `xrEndSession` cleanly.

Its logs include the recommended and selected eye sizes, swapchain formats, offered and current refresh rate, every predicted display time and period, both located eye poses and asymmetric FOVs, and frame gaps inferred from predicted-time jumps. A frame gap isn't the compositor's own reprojection counter. The probe writes stderr to `NGBFrameVRProbe.log` in its working directory; set `NGB_VR_PROBE_LOG` to choose another path.

The pure bridge checks need no disc, headset, OpenXR SDK or Vulkan runtime:

```sh
cmake -S tools/vr -B build/vr-host-checks
cmake --build build/vr-host-checks
ctest --test-dir build/vr-host-checks --output-on-failure
```

On 2026-12-01 the host checks passed 1/1 and the clean AArch64 package passed ELF validation. The final 30.02-second run used Steam title `NGBFrameVRProbe`, app ID `2191671308`, and presented 2153 frames. The runtime recommended 1728x1728 per eye and selected `VK_FORMAT_R8G8B8A8_SRGB` (43), with three swapchain images per eye. The refresh-rate extension reported 120 Hz, while predicted frame periods settled to 13.889 ms (72 Hz) after four startup frames. Those rates differed in this run. The predicted-time counter recorded five startup skips and none from frame 5 onward. OpenXR ended the session cleanly with `result=ok`. See [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md) for the measured poses, FOVs and log excerpt. No eye images were captured.

### Retained Renderer Gate, 2026-12-01

The VR-enabled game has an owned retained-frame path. Set `NGB_VR=0 NGB_VR_RETAIN=1` to exercise it flat without an OpenXR session. I tested it as `NGBFrameVR2`, with `NGB_SAVE_DIR`, `NGB_CONFIG_DIR` and `NV2A_SHADER_CACHE` inside that title's own state directory. Its launcher uses `NGB_GAME_DIR=/home/steamos/.local/share/NGBFrame/game` directly and checks that `default.xbe` is readable. It never enters the disc installer.

The gate uses `NGB_VR=0`, `NGB_D3D_THREAD=1`, `NGB_D3D_SYNC_COMPILE=1`, render scale 1 and MSAA 1. Set `NGB_VR_RETAIN_CHECK=1`, `NGB_VR_RETAIN_EVICT=1`, `NGB_VR_RETAIN_TRIGGER=<own-state>/retain.now` and `NGB_VR_RETAIN_DUMP=<own-state>/cap` in the one-shot diagnostics file. Create the trigger after Chapter 1 has loaded. The check interrupts the game's visibility tests between batches, replays each checked frame three times at each test, and compares the pictures and target baselines. It also retires cached textures so the retained frame has to keep its original GPU versions.

Chapter 1 frames 17737 through 17739 passed all 18 comparisons at 720x480 with zero different bytes. Every starting baseline stayed unchanged. Six real guest query results remained 162 or 0 pixels, matching their counts before replay. Each frame retained 67 retired texture images; two guest vertex ranges had been overwritten before later replays. The exact measurements and reproduction switches are in [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md#flat-ownership-checks).

The normal flat renderer compiled with all 205 compiler commands unchanged, and the VR host CTest passed 1/1. Those flat checks are separate from the game's stereo measurements below.

### Fixed-Function Stereo, 2026-12-01

Build and install the separate title from WSL:

```sh
NGB_FRAME_WORK=~/build/ngb-vr2 NGB_FRAME_ZIG=/path/to/zig-0.16/zig tools/steam_frame/build.sh --vr
export FRAME_SESSION=ngb-frame-vr
export FRAME_PURPOSE="<your session name>: NGB stereo install"
tools/steam_frame/frame.sh vr-install ~/build/ngb-vr2/package/NGBFrameVR-<build-id>
```

Its launcher uses `~/.local/share/NGBFrame/game` as installed input. `NGB_GAME_DIR` can point to another already-installed directory. It checks `default.xbe` and never invokes disc extraction. Saves, settings, shaders and logs belong to `~/.local/share/NGBFrameVR`; installing it doesn't change `NGBFrame` or that title's state. The launcher skips the desktop settings screen, uses the recorded Direct3D renderer, and loads OpenXR from its packaged `lib` directory.

`vr-claim`, `vr-start`, `vr-stop` and `vr-release` use the same shared booking protocol as the flat helper. Normal launch is through the `NGBFrameVR` Steam shortcut. The VR title's `diag.env` is one-shot too. `NGB_FRAME_SECONDS` asks the XR host to end its session; the launcher's timeout is a fallback. Never change audio sinks for a diagnostic. Set `NGB_AUDIO=0 SDL_AUDIODRIVER=dummy` for an unattended run.

The renderer uses the game's own captured camera and fresh OpenXR views for each display frame. Both eyes redraw the same newest completed game frame. The game clock stays at 60 Hz. Fixed-function world and skinning are supported; primary programmable draws, HUD and other screen-space work are skipped with counts in the log. Menus and movies clear the eyes when they have no supported world draw. `NGB_VR_MIRROR=1` enables the flat desktop picture for inspecting those screens during bring-up. Semantic HUD and cinema composition remain later rounds.

`NGB_VR_WORLD_SCALE` is a startup game-units-per-metre override, default 1. Render scale 1 and MSAA 1 draw the main targets at 720x480 and upscale into 1728x1728 R8G8B8A8_SRGB swapchains. The log distinguishes game FPS from stereo display FPS, reports GPU time for the pair, and counts prediction gaps after learning the stable predicted-time cadence. That gap count isn't SteamVR's compositor reprojection count.

For an image check, create `NGB_VR_CAPTURE_TRIGGER` after setting `NGB_VR_CAPTURE_DIR` to an existing directory. It captures one acquired XR image per eye plus camera sidecars. `NGB_VR_FREEZE_FILE` holds a completed tape and its canonical reference while the game keeps running. `NGB_VR_DESK=1` enables the focused-controller-input stop guard. A `NGB_VR_POSE_FILE` containing `yaw pitch identity` affects capture only: after readback, both acquired images are redrawn with live views before release. Synthetic views are never submitted to the compositor. Delete the controls after the check.

The Chapter 1 image check used retained frame 13717: 459 stereo world draws per eye, 12 skipped programmable draws, 8 skipped 2D draws and no unmatched camera. Identity eyes were byte-identical and within 1/255 of the resized canonical picture. Near-ground disparity was 19.30 px versus 5.79 px on distant cliffs after FOV rectification. Scripted yaw and pitch moved the view in the expected direction. Repeated neutral captures were identical at matching FOVs; alternating runtime FOVs produced subpixel median reprojection residuals in both eyes, with no flip. Full camera, timing and ownership measurements are in [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md#round-3-fixed-function-stereo).

The final 37.912-second Chapter 1 measurement averaged 72.006 stereo fps with zero additional predicted-time gaps, while the game averaged 59.986 fps. Both eyes together used 3.140 ms GPU on average, maximum 3.556 ms across 2760 pairs. The entire 21400-frame run had 3 gaps before that measurement and 10 from the deliberate image readback. The integrated flat ownership rerun also passed all 18 exact comparisons and six query checks. The complete `NGB_VR=OFF` game built with all 205 compile commands unchanged; the bridge host checks passed 1/1.

### Sharp Eyes, 2026-12-02

The primary eye targets now use the recommended 1728x1728 size; the flat game's targets stay at their own resolution. Chapter 1 held 71.997 stereo fps with zero additional prediction gaps over 39.627 seconds. GPU time for both eyes averaged 6.200 ms, maximum 7.501 ms across 2880 pairs. I inspected both swapchain pictures beside the waterfall and kept this size. Identity captures retain the native target size and still match the canonical picture within 1/255 after transfer. Programmable shader and effect coverage are measured separately in round 4 of [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md).

### Programmable Stereo, 2026-12-02

Round 4 now captures programmable clip positions before the Xbox viewport suffix and corrects them with the camera retained with each draw. Five shader families were reached across Chapter 1 and the dojo mission. Shadow coordinates stay in light space. Proven scene-copy coordinates use the current eye, with the game's bump displacement preserved. The target graph follows resolved texture inputs and copies, gives each eye its own scene targets, and rejects previous-camera inputs instead of borrowing canonical or other-eye pixels.

The final Chapter 1 waterfall check held 72.007 eye fps with no added prediction gaps over 39.710 seconds, at 6.804 ms GPU for both 1728x1728 eyes. The final combat check held 72.004 fps with no added gaps over 40.187 seconds, at 5.029 ms GPU. Maximum pair times were 8.037 and 7.406 ms. The game averaged 59.000 fps in the waterfall view and 59.949 fps in combat, with its 60 Hz clock unchanged. Startup, asset loads and deliberate image readbacks produced gaps outside those windows; the counters aren't compositor reprojection measurements.

The final Chapter 1 capture draws all 12 programmable draws that the sharp-eyes milestone skipped. The combat capture draws 22 programmable draws; neither capture skips an unsupported program or reads prior-camera scene history. Full-eye effects cover both views. HUD and mission text remain skipped for round 7, with a reason in the log. The identity eyes match exactly and differ from the resized flat reference by at most 1/255. Both-eye pictures, shader inventory, timing and FOV-repeat checks are recorded in [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md#round-4-sharp-eyes-and-programmable-stereo).

Set `NGB_VR_INVENTORY_DIR` to an existing private diagnostic directory to dump reached vertex programs and their first retained matrices/constants, including cache hits. `[xr-draw]` reports treatment and reason; a swapchain capture lists each draw and resolved scene input. `[xr-program]` records the actual corrected pipeline and scene-coordinate mask. Normal logs deduplicate recurring draw classifications.

The final host checks passed 2/2. The complete flat Frame game builds with `NGB_VR=OFF`, and its 205 compiler commands match `a9c5631` byte for byte. This check uses a private build copy; the installed flat title stays untouched.

### Round 7: HUD Layer, 2026-12-02

The VR title now shows the game's HUD. Its 2D draws go to their own transparent quad layer, 1.5 m out and about 40 degrees wide, following head yaw and pitch but never roll. They're drawn once per game frame over black and over white, so alpha comes from the pair and the game's own alpha is never trusted. The world eyes never get HUD pixels, and a frame with no world puts its whole 2D screen on the layer. The Bow Crosshair has its own small quad along the game's aim ray. `NGB_VR_HUD_DISTANCE`, `NGB_VR_HUD_SCALE` and `NGB_VR_HUD_VISIBLE` are startup settings for now.

Chapter 1 puts 7 draws on the layer and the dojo fight 71, with none left unclassified. Both held 72 eye fps with no missed frames. GPU for both eyes went from 6.31 to 6.50 ms in Chapter 1 and from 4.83 to 5.04 ms in the dojo with the layer on. The world eyes are byte-identical with the layer on and off, and the identity eye plus the layer matches the flat frame over the HUD within 0.2/255 in Chapter 1 and 1.7/255 in the dojo. Scripted runs now drive the game through `NGB_VR_INPUT_SCRIPT`, since the VR title doesn't read `RECOMP_PAD_HOST`. Details and reproduction are in [round 7](VR_ARCHITECTURE.md#round-7-hud-layer).

The host checks passed 3/3. With `NGB_VR=OFF` all 205 flat compile commands match `197952e`, and the preprocessed `backend.cpp`, `threaded.cpp`, `hle.cpp`, `shaders.cpp` and `texture.cpp` are byte-identical.

### Round 8: Menus, Movies and Cutscenes, 2026-12-02

The VR title now shows everything from boot. Menus, title screens, chapter text and loading screens show the game's own picture on a world-locked panel 2 m out, about 50 degrees wide. Movies use the same panel at the cinema's size, 3 m out and 3.6 m wide. In-engine cutscenes play on a stereo cinema of that size, the game's own camera 32 mm either side of centre. Play stays in the world with the HUD on its layer. Every switch fades through black, and the game's own fades over play now darken the eyes, the HUD and any panel together through one fade quad.

Across two boot-to-Chapter-1 runs the panel held 71.98 eye fps and movies 71.99 with no missed frames at about 0.24 ms GPU, and the cutscene cinema cost 7.17 ms for both eyes once per game frame. Play held 72 fps apart from the load into Chapter 1. Pause and the Quick Menu weren't reached by the scripted input. `NGB_VR_CUTSCENES=immersive`, `NGB_VR_MENU_DISTANCE`, `NGB_VR_CINEMA_DISTANCE`, `NGB_VR_CINEMA_WIDTH` and `NGB_VR_FADE_ON_TRANSITION` are startup settings for now. `NGB_VR_CAPTURE_TRANSITIONS=1` captures each scene change, and `tools/vr/composite_layers.py` composites a capture's layers as each eye sees them. Details are in [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md#round-8-menus-movies-cutscenes-and-fades).

With `NGB_VR=OFF` all 205 flat compile commands match `daa15f7`, and the preprocessed `backend.cpp`, `threaded.cpp`, `hle.cpp`, `shaders.cpp`, `texture.cpp`, `cutscene_skip.c` and `pc_menu.c` are byte-identical. The host checks passed 3/3.

### Round 9: Frame Controllers, 2026-12-02

The VR game reads OpenXR actions directly into Xbox port 0. It doesn't open an SDL controller or require Steam Input. I use `XR_VALVE_frame_controller_interaction` and `/interaction_profiles/valve/frame_controller_valve`, the same profile as the probe. Steam owns its system button.

| Frame Control | Xbox Input or VR Action |
| --- | --- |
| Right A, B, X, Y | A, B, X, Y |
| Left D-Pad | D-Pad |
| Left Stick | Left Stick, Including Click |
| Right Stick | Right Stick, Including Click; the Game's Camera |
| Left Trigger | Left Trigger, Analog |
| Right Trigger | Right Trigger, Analog |
| Left Bumper | Black, Matching the Existing Flat Map |
| Right Bumper | White, Matching the Existing Flat Map |
| Right Menu | Start; Takes Priority over View |
| Left View, Short Press | Back on Release; B in Menus |
| Left View, Hold for 1 s | Recentre Once; Suppresses the Short Press |
| Menu + View | Start Only; No Recentre or Delayed Back |
| Left and Right Grips | Reserved; No Xbox Button |
| Game Rumble | Both Controllers |

The View hold follows the shared controller standard. It resets horizontal position and heading in the XR reference space. The game's camera angles and height stay unchanged. Stick clicks keep their Xbox meanings. Releasing Menu while View is still held doesn't turn the chord into a recentre. After focus returns, all buttons, sticks, triggers and grips must return to neutral before the pad rearms.

Rumble runs through the shared `sfvr` haptics queue. `NGB_VR_HAPTICS` sets startup strength from 0 to 1, default 0.6. Focus loss clears input and stops both haptic outputs. A View tap produces a 90 ms pulse so the 60 Hz game can see it. The normal launcher no longer sets `NGB_NO_SETTINGS`: it already starts without `--settings`, and removing that variable lets settings save normally.

The flat `NGBFrame` keeps its SDL route: Frame pair, Steam Input's stock Gamepad layout, virtual Xbox pad, SDL, then the game's existing bindings. The Frame pair is Steam controller type 21, which the installed client always routes through Steam Input. Its virtual gamepad is `28de:11ff`; the installed SDL mapping covers both sticks, analog triggers, bumpers, face buttons, D-Pad, Start, Back and clicks. No replacement SDL mapping or forced per-title override is needed. In Steam's Controller Layout, Gamepad is the matching template if a custom layout has replaced it.

I checked a fresh private flat Steam title with the packaged launcher and no `--settings` or `NGB_NO_SETTINGS`. It entered the game and reached 60 fps. The Frame pair wasn't connected to Steam during that check, so physical flat input remains a separate check. I didn't change the installed flat title, its state, or its game files.

The VR diagnostic accepted all 22 suggested paths. Its runtime inventory reported 20 bound input actions; Steam's saved binding JSON also contained both haptic outputs. All 37 scripted action samples reached the production game pad, including focus loss, neutral rearming and Menu priority. The session ended cleanly after 2100 XR frames with zero predicted-time gaps. These are controller-routing measurements, not gameplay or compositor timing claims. The host checks cover rumble calls without buzzing the controllers during a scripted run. See [round 9's architecture and reproduction notes](VR_ARCHITECTURE.md#round-9-openxr-controller-input).

The round 9 package is a separate artifact for integration. The installed `NGBFrameVR` wasn't replaced. Temporary Steam titles `NGBFrameVR9` and `NGBFrameFlat9` were removed after their checks. Menu composition still depends on round 8.

### Round 6: Smooth Motion at the Display Rate, 2026-12-02

The world no longer moves in 60 Hz steps with a repeated frame every five or six refreshes. Each display frame shows the game a short delay behind its predicted display time, part of the way between two retained game frames: the camera, fixed-function worlds, texture scrolls and Ryu's cloth are lerped, vertex shader draws stay as drawn. Cuts, scene changes, the cinema and frozen or dropped frames show the newer frame as drawn. The game's clock, audio and input aren't touched. `NGB_VR_INTERP=0` turns it off and `NGB_VR_CADENCE_LOG` logs the shown camera per display frame.

In Chapter 1 the camera repeated a step on 29.9% of moving display frames with it off and 3.7% with it on, and the step spread (median CV) went from 0.707 to 0.297. Both eyes and the HUD took 6.77 ms GPU in play. The delay ran 20 to 98 ms, median 44 ms. Matching now runs on a worker thread, so the renderer thread does the same work with it on or off: clean A/B windows held 58.10 game fps on against 58.23 off, 72 eye fps with no misses either way, and 2.7% of moving frames repeated a step against 25.4%. The delay sits near 26 ms in calm play but ran 55 ms median, because renderer hitches that happen with it on or off raise it for a second or two. Pause shows the game's menu on the panel, and the Quick Menu (with `quick_menu_scale` set) shows over the dimmed world with its cards. Details are in [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md#round-6-predicted-time-presentation).

With `NGB_VR=OFF` all 205 flat compile commands match `9726603`, and the preprocessed `backend.cpp`, `threaded.cpp`, `hle.cpp`, `shaders.cpp`, `texture.cpp`, `cutscene_skip.c` and `pc_menu.c` are byte-identical. The host checks passed 3/3, including 72 and 90 Hz scheduling checks.

### First Headset Test Fixes, 2026-12-02

Three fixes to the full VR build. The Quick Menu is on by default in the VR title now, so D-pad Up opens it. The flat title keeps it off unless chosen. Cutscenes no longer judder: the cinema is drawn every display frame and blends between game frames within a shot, never across a cut. Close-ups no longer pop out of the screen: the cinema's separation and convergence follow each shot's depth, read from a small grid of the game's own depth.

In a boot-to-Chapter-1 run on a private test title, with the settings file copied from `NGBFrameVR`, D-pad Up in play opened the Quick Menu and its cards went on the panel. In the opening cutscene the camera repeated a step on 16.7% of steady display frames before (spread 0.448) and 1.4% after (0.022), and a capture between two frames shows nothing doubled or torn. Measured from the eye pictures, a close-up went from 4.08 degrees in front of the screen to 0.40, a long-lens shot from 4.69 degrees behind it to 1.00, and the wide waterfall shot stayed at +0.40 to +0.90. The Quick Menu capture shows its card over the dimmed world. Play held 59.4 to 59.7 game fps, 72 eye fps and a delay median of 27 ms on one path through the opening, as 437fb79 did; on the other path the 20 s after the cutscene dipped to 44 to 52 fps with blending on, which is still open. The details and what's still open are in [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md#first-headset-test-fixes).

With `NGB_VR=OFF` all 205 flat compile commands match `437fb79`, and the preprocessed `backend.cpp`, `threaded.cpp`, `launcher.c`, `hle.cpp`, `shaders.cpp`, `texture.cpp`, `cutscene_skip.c` and `pc_menu.c` are byte-identical. The host checks passed 3/3.
