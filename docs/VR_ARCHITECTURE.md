# Ninja Gaiden Black VR Architecture

2026-12-01

This document records the first two VR rounds. They add a build boundary, a pure renderer bridge, host-driven checks and a standalone OpenXR/Vulkan probe. They do not make the game renderer stereo yet.

## Round 0: Build Boundary and Bridge

`NGB_VR` is off by default. CMake rejects it unless `NGB_STEAM_FRAME` and the NV2A Vulkan renderer are enabled. Linux x86-64, Windows, macOS, Android and the flat Frame build therefore don't compile the VR sources.

With `NGB_VR=ON`, CMake builds `ngb_vr_bridge` from `src/vr/bridge.cpp` and links it to the renderer object target and the game host. The bridge headers are in `src/vr/bridge.h`; they don't include OpenXR, Vulkan or generated game headers. The Frame probe links this same library.

The injectable `XrInterface` has four operations: wait for a frame, begin it, locate two views at the returned display time, and end it with either a completed projection or no layers. `runFrame()` keeps that order and hands the render callback the same timing, poses and FOVs that the interface receives at submission. A host check can replace the runtime with a fake interface and inspect the whole call sequence.

The pure math uses OpenXR axes (+X right, +Y up, -Z forward), column-major matrices and Vulkan clip coordinates. `makeEyeMatrices()` inverts each OpenXR eye pose, scales its meter translation by `worldUnitsPerMeter`, and builds an asymmetric FOV projection with a vertical Vulkan flip and depth range [0, 1]. `predictDisplayTime()` advances an OpenXR nanosecond timestamp by whole display periods with overflow saturation. The probe uses the runtime's predicted time directly; the prediction helper is for a later presentation scheduler.

Run the host checks on any C++20 host without configuring the game project:

```sh
cmake -S tools/vr -B build/vr-host-checks
cmake --build build/vr-host-checks
ctest --test-dir build/vr-host-checks --output-on-failure
```

They cover 72 and 90 Hz time prediction, overflow and invalid periods, eye translation scale, asymmetric left/right and up/down projection offsets, Vulkan depth, inverse eye rotation, invalid poses and FOVs, the two-eye frame protocol, matched predicted time, and empty standby frames.

## Round 1: Standalone Frame Probe

The Frame-only `NGBFrameVRProbe` target is enabled by `NGB_VR`. `NGB_VR_PROBE_ONLY=ON` stops the project configure before `xboxrecomp` and generated game sources, so the probe builds without the disc. `tools/steam_frame/build.sh --vr-probe` selects that path and packages the probe with the OpenXR loader.

The build reuses the Frame ports' Khronos OpenXR SDK release 1.1.63 and SHA-256 `5b8dac0608f49498fe8e95f562fe6bcf0bc781e561f137348a8c251d06a88b6f`. The loader is built for AArch64 and copied to `lib/libopenxr_loader.so.1`; the probe opens it with `dlopen`, so the ordinary Frame build doesn't acquire an OpenXR dependency.

Build the package from WSL:

```sh
NGB_FRAME_ZIG=/path/to/zig-0.16/zig tools/steam_frame/build.sh --vr-probe
```

Launch `NGBFrameVRProbe` through its Steam shortcut; it runs for 30 seconds by default. Its command line accepts `--seconds N` for 1 to 3600 seconds. Right A exits through the Frame controller profile. The probe requires `XR_VALVE_frame_controller_interaction` and an accepted right A click binding, and fails startup if either is missing. The runtime can start before the headset is focused, so the probe keeps polling session events until it can run frames.

The probe requires `XR_KHR_vulkan_enable2` for device and session setup, plus `XR_KHR_vulkan_enable` to enumerate the runtime's required Vulkan instance and device extensions. It creates the Vulkan instance, selects the runtime's physical device, creates the device and session, and binds that Vulkan device to OpenXR. It creates one color swapchain per eye at each view's recommended size, chooses a color-attachment format from the runtime list, and submits one opaque projection layer. It clears the left and right eyes to different colors. A small white marker is projected from a fixed point two meters forward in LOCAL space, so it moves across the eye images with head rotation and translation.

Each XR frame follows this path:

```text
xrWaitFrame
  -> xrBeginFrame
  -> while focused, sync the exit action; locate both eyes at predictedDisplayTime
  -> acquire and wait for both swapchain images
  -> clear both eye images and project the LOCAL-space marker
  -> wait for Vulkan work, release both images
  -> xrEndFrame with the same eye poses and FOVs
```

When the session loses focus, the probe stops syncing controller actions; OpenXR reports those actions inactive outside `FOCUSED`. `SYNCHRONIZED` frames with `shouldRender=false` still end cleanly with no layers. It logs state changes, including focus loss and stop/exit, and ends a session on timeout or controller press. Cleanup waits briefly for the runtime's stopping event before destroying swapchains, spaces, the session and the Vulkan objects. A successful run logs `result=ok` only after at least one XR frame and a completed `xrEndSession`; otherwise it returns a failure status.

Per-frame logs include predicted display time, period and derived rate, `shouldRender`, application-side frame duration, both eye positions and orientations, all four FOV angles, and a running miss estimate. The estimate counts skipped periods when consecutive predicted display times jump; it is not SteamVR's compositor reprojection count. Startup logs include runtime and system, Vulkan device, view recommendations and maxima, selected format, supported refresh rates and the active rate when `XR_FB_display_refresh_rate` is available. The display period remains the rate source for every frame.

## Verification Record

On 2026-12-01 I ran the host checks on commit `b86f57e`; CTest passed 1/1. The Frame package built for AArch64, passed the ELF checks, and carried clean source metadata. I compared the flat Frame compile database with the parent commit: both had 162 translation units, and the compiler arguments matched with `NGB_VR=OFF` after normalizing source/build paths and object output paths.

I installed the package as its own Steam title, app ID `2191671308`. Steam logged its process added and removed at 22:25:19 JST. The expected application journal had no probe lines, so I couldn't confirm session creation or measure eye size, format, refresh, display timing, poses, FOVs, missed frames, or session shutdown. I stopped at that gate. No eye images were captured, and the Frame runtime result remains unverified.

## Current Renderer Inventory

These source facts come from the renderer and the source review that planned this work. Game-specific coverage still needs the disc-derived build.

| Area | Current source fact | VR work still needed |
|---|---|---|
| Recorded work | `gpu::Recorded` stores ordered renderer operations and state; interpolation restores and replays batches. | Keep complete frame records and owned resource versions alive through both eye renders. |
| Cameras | The renderer has view, projection and world state; the fixed-function and programmable vertex paths consume camera data differently. | Feed both eye cameras through every path and preserve camera-dependent outputs. |
| Targets and effects | Shadow, refraction, haze, bloom, copies and temporal effects use renderer targets. | Inventory eye dependencies, shared work, feedback and history before replaying. |
| Visibility | The game builds its own culling data from its camera. | Widen visibility for head movement without changing simulation or unrelated AI tests. |
| HUD and menus | Native HUD, menus and screen-space passes are part of the existing presentation path. | Classify and compose each pass with explicit depth, anchoring and transition rules. |
| Timing | The game advances on its emulated 60 Hz vblank; interpolation already replays recent work. | Keep simulation at 60 Hz and schedule presentation against each predicted XR display time. |

The probe is the base for later renderer rounds, not evidence that the game has stereo shader coverage, widened guest visibility, retained resources, semantic HUD composition, or a measured Frame GPU budget.

## Later Rounds

The main open questions are whether every reached programmable shader can be transformed from the game's camera to an eye camera, which resources need snapshots at their consumption point, and how to widen game visibility without changing game logic. Later rounds also need to classify target graphs, shadows, water, haze, bloom and temporal history; extract or anchor HUD and menus; and preserve cuts, movies, fades and pauses.

The pure matrices need identity-eye and runtime image checks before they become the renderer's production camera path. A later timing round should compare the 60 Hz game tick with the runtime's 72/90 Hz display periods. Performance choices, including multiview and render scale, depend on measured stereo cost on the Frame. No refresh-rate request or mid-session swapchain recreation belongs in this probe.
