# Ninja Gaiden Black on the Steam Frame

2026-12-01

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

Follow the Frame booking rules in the steam-frame-porting playbook (`references/sharing-frame.md`). `frame.sh` books the Frame, refuses if another title is running, copies the package to `/home/steamos/devkit-game/NGBFrame` and makes the shortcut if it isn't there yet:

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

## On the Frame, 2026-12-01

The pipeline on the USA disc (title `5443000D`, `default.xbe` md5 `5544bbbe3f717c49b9428c6a84ef151c`) took 201 s in WSL, unpacking included: 6.0 GB of game files and 89 MB of generated C in 51 files. The package build after it took 110 s and the binary is 30 MB. `xboxrecomp/tools/xiso` doesn't read a .7z, so I pulled the .iso out first (Windows' own `tar.exe` reads 7z). WSL's Python had no pip or venv, so I made the venv with `--without-pip` and unpacked the capstone wheel from PyPI into it; the pipeline then skips its pip step.

The game's installer unpacked the 6.3 GB ISO on the Frame at first launch with no prompt, in about 15 s. Flat under Steam Linux Runtime 4, it ran the warnings, the boot movie, the title and the attract demo at 60 fps, with the movie at its own 30. Of 579 half-second windows, 500 were at 60 fps; the worst frame in each window had a median of 19.3 ms, 95th percentile 34.4 ms, and the 433 ms one was the first window after start. The Direct3D renderer's GPU time per frame was 0.2 ms on the title and 1.5 to 2.7 ms in the attract demo, with no waits for the GPU.

A second run drove the pad through New Game, the prologue and the Book of the Fiends into Chapter 1 and walked Ryu up the path by the waterfall. Those 85 s of play held 60 fps in 166 of 170 windows (the rest 58 to 61), worst frame per window median 18.8 ms, 95th percentile 21.6 ms, max 56 ms, and 1.0 to 1.35 ms of GPU per frame. The Book of the Fiends screen runs at 30, as it does on the Xbox.

Turnip (Mesa 27.0.0-devel, Adreno 750, Vulkan 1.4.363) has everything both renderers ask for, the NV2A ones included (`geometryShader`, `depthClamp`, `occlusionQueryPrecise`, `shaderClipDistance`, BC textures, push descriptors, custom border colours, dynamic rendering, synchronization2). The Frame's kernel (7.2.0) uses 4 KiB pages.

## What's left

- Controller bindings for the Frame's controllers, then VR.
- The arcade programs (NinjaTrilogy, NinjaTomoe) aren't in the package yet: run `tools/pipeline_trilogy.sh` and `tools/pipeline_trilogy.sh tomoe`, then build and ship them beside the game.

## VR bring-up

Updated 2026-12-01.

`NGB_VR` is off by default and only works with the Steam Frame Vulkan build. It adds the renderer-facing `ngb_vr_bridge` target and the standalone `NGBFrameVRProbe`. The bridge has no generated-game includes, so the probe can be built before the disc is available. The game renderer is still mono at this point; later rounds will consume the bridge for stereo rendering.

From WSL, build a probe package without the disc:

```sh
NGB_FRAME_ZIG=/path/to/zig-0.16/zig tools/steam_frame/build.sh --vr-probe
```

The package lands under `~/build/ngb-frame/package/NGBFrameVRProbe-<build-id>`. This path reuses the pinned OpenXR SDK 1.1.63 loader, builds it for AArch64 and includes it beside the probe. The loader is loaded only by the probe. The Frame runtime must offer `XR_KHR_vulkan_enable` and `XR_KHR_vulkan_enable2`; the first supplies the runtime's required Vulkan extension lists and the second creates the Vulkan device and session. `tools/steam_frame/build.sh --vr` enables `NGB_VR` for a Frame game build too; with generated game code present it packages the game, probe and loader together.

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

The VR-enabled game now has an owned retained-frame path behind `NGB_VR_RETAIN=1`. It still presents flat. I tested it as `NGBFrameVR2`, with `NGB_SAVE_DIR`, `NGB_CONFIG_DIR` and `NV2A_SHADER_CACHE` inside that title's own state directory. Its launcher uses `NGB_GAME_DIR=/home/steamos/.local/share/NGBFrame/game` directly and checks that `default.xbe` is readable. It never enters the disc installer.

The gate uses `NGB_D3D_THREAD=1`, `NGB_D3D_SYNC_COMPILE=1`, render scale 1 and MSAA 1. Set `NGB_VR_RETAIN_CHECK=1`, `NGB_VR_RETAIN_EVICT=1`, `NGB_VR_RETAIN_TRIGGER=<own-state>/retain.now` and `NGB_VR_RETAIN_DUMP=<own-state>/cap` in the one-shot diagnostics file. Create the trigger after Chapter 1 has loaded. The check interrupts the game's visibility tests between batches, replays each checked frame three times at each test, and compares the pictures and target baselines. It also retires cached textures so the retained frame has to keep its original GPU versions.

Chapter 1 frames 17737 through 17739 passed all 18 comparisons at 720x480 with zero different bytes. Every starting baseline stayed unchanged. Six real guest query results remained 162 or 0 pixels, matching their counts before replay. Each frame retained 67 retired texture images; two guest vertex ranges had been overwritten before later replays. The exact measurements and reproduction switches are in [VR_ARCHITECTURE.md](VR_ARCHITECTURE.md#flat-ownership-checks).

The normal flat renderer compiled with all 205 compiler commands unchanged, and the VR host CTest passed 1/1. This build does not yet render the game into OpenXR eyes. The probe's 72 Hz result above is not a game-rendering measurement.
