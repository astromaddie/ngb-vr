# Ninja Gaiden Black VR Architecture

2026-12-01

This document records the VR build boundary, bridge, OpenXR probe and retained renderer. Round 2 now owns the draw inputs and frame-start targets. The game renderer is still mono; the flat ownership checks come before the round 3 camera and XR connection.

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

The Frame shortcut starts the binary with no log capture, so the probe sends its stderr to `NGBFrameVRProbe.log` in its working directory. Set `NGB_VR_PROBE_LOG` to use another path.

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

On 2026-12-01 I ran the host checks on commit `b86f57e`; CTest passed 1/1. The AArch64 Frame package passed the ELF checks and carried clean source metadata. I compared the flat Frame compile database with the parent commit: both had 162 translation units, and the compiler arguments matched with `NGB_VR=OFF` after normalizing source/build paths and object output paths.

The first Steam launch exposed a packaging issue. The Frame toolchain disables build RPATHs, but the probe loads the OpenXR loader from its sibling `lib` directory with `dlopen`. I set `SKIP_BUILD_RPATH=FALSE` for the probe target; the package now carries `RUNPATH=$ORIGIN/lib`. I also added a file log because Steam didn't retain the probe's stderr in its journal.

I ran the clean package from commit `c11e09b` as the separate Steam title with app ID `2191671308`. SteamVR/OpenXR 2.19.4 reported 1728x1728 recommended images for both eyes, a maximum of 8192x8192, three swapchain images per eye, and `VK_FORMAT_R8G8B8A8_SRGB` (43). `XR_FB_display_refresh_rate` offered and reported 120 Hz. After four startup frames, `xrWaitFrame` settled at 13.889 ms (72 Hz); the refresh-rate reading and predicted period don't match, so I recorded both.

The run lasted 30.02 seconds and presented 2153 frames. Its session reached `FOCUSED` and ended through `STOPPING`, `IDLE` and `EXITING`. The predicted-time gap counter saw five skips during startup: two at frame 2 and three at frame 4. Frames 5 through 2153 had no further predicted-time skips. This counter doesn't report SteamVR compositor reprojection. A representative frame logged both eye poses and asymmetric FOVs:

```text
[probe] frame=100 predicted_ns=87703767419704 period_ms=13.889 rate_hz=72.00 shouldRender=1 status=presented layer=projection missed=0 total_missed=5 app_ms=13.831
[probe] view=left pose_m=(-0.8068,-0.7788,-0.3527) quat_xyzw=(0.04228,0.26308,0.00869,0.96381) fov_deg=(L-58.88,R50.67,U49.51,D-60.05)
[probe] view=right pose_m=(-0.7469,-0.7761,-0.3879) quat_xyzw=(0.04228,0.26308,0.00869,0.96381) fov_deg=(L-50.24,R59.15,U49.65,D-59.71)
[probe] session end=clean state=EXITING
[probe] result=ok session_started=1 session_ended=1 runtime_failed=0
```

No eye images were captured.

## Current Renderer Inventory

These source facts come from the renderer and the source review that planned this work. Game-specific coverage still needs the disc-derived build.

| Area | Current source fact | VR work still needed |
|---|---|---|
| Recorded work | `gpu::Recorded` stores ordered renderer operations and state; interpolation restores and replays batches. | Owned tapes, draw inputs and target baselines now exist; connect them to XR requests after the flat gates. |
| Cameras | The renderer has view, projection and world state; the fixed-function and programmable vertex paths consume camera data differently. | Feed both eye cameras through every path and preserve camera-dependent outputs. |
| Targets and effects | Shadow, refraction, haze, bloom, copies and temporal effects use renderer targets. | Inventory eye dependencies, shared work, feedback and history before replaying. |
| Visibility | The game builds its own culling data from its camera. | Widen visibility for head movement without changing simulation or unrelated AI tests. |
| HUD and menus | Native HUD, menus and screen-space passes are part of the existing presentation path. | Classify and compose each pass with explicit depth, anchoring and transition rules. |
| Timing | The game advances on its emulated 60 Hz vblank; interpolation already replays recent work. | Keep simulation at 60 Hz and schedule presentation against each predicted XR display time. |

The probe is the base for later renderer rounds, not evidence that the game has stereo shader coverage, widened guest visibility, retained resources, semantic HUD composition, or a measured Frame GPU budget.

## Round 2: Retained Renderer Ownership

Updated 2026-12-01.

I kept the existing `Recorded` command tape and Vulkan renderer. With `NGB_VR` enabled, `NGB_VR_RETAIN=1` retains the newest completed frame. The canonical renderer still executes batches and releases PFIFO progress as before. The recorder owns the starting `State`, headers, `Peek` and ordered batches. It keeps a separate tape for the next frame while the completed one remains available for replay.

Each canonical draw copies the ranges produced by the input assembler, including every consumed stream, converted or gathered vertices, UP data and indices. The copy happens where the draw consumes them, so a later write to the same guest address cannot change the retained draw. The original view, projection, worlds and shader constants travel in the tape's state changes.

Texture bindings retain the exact resolved GPU image and its lifetime token. This includes the palette and texture-pack version used by the canonical draw. Cache replacement retires the old image, but cannot free it while a retained frame holds it. Render-target bindings keep their dependency and the original invalidation decision instead of pinning a canonical output image. Replay resolves those dependencies against its own target map.

The frame-start baseline owns copies of colour, depth, stencil and feedback targets, plus the glow and quick-menu scratch images. Each replay starts with a fresh working copy. It cannot accumulate a temporal effect into its next replay or mutate the next canonical frame's targets. Draw classification, HUD history, quality, effective quick-menu state and draw order also start from that frame's history. Each draw latches the bloom and aspect settings used for its geometry and effects. Canonical draws upload the captured bytes too, closing the gap between taking a copy and consuming it.

Canonical and replay submissions have separate command pools, command buffers, upload rings, descriptor pools, fences and query state. The completed frame's uploads and baseline copies precede replay on the shared queue. Switching preserves the next canonical command buffer, including an open rendering scope and its attachment bindings. A logical visibility test stays with the canonical context. The replay has no visibility query pools and never publishes guest reports or frame counters. Its terminal `Present` selects the raw front target; it does not call the flat presenter or advance the canonical HUD and presentation histories.

The first implementation waits for replay GPU work before releasing its working targets. It also allocates fresh target copies for each replay. Those are deliberate correctness costs to measure before a display-rate path reuses working allocations. Nothing retains transient descriptor sets or upload-ring offsets as persistent draw resources.

### Flat Ownership Checks

`NGB_VR_RETAIN_CHECK=1` enables the production gate. Use `NGB_D3D_THREAD=1`, `NGB_D3D_SYNC_COMPILE=1`, render scale 1 and MSAA 1. Set `NGB_VR_RETAIN_FROM` to a canonical frame number, or set `NGB_VR_RETAIN_TRIGGER` to a path and create that file once gameplay is ready. The trigger is consumed once. The next three frames retain their raw canonical front pictures. `NGB_VR_RETAIN_DUMP` names an existing directory for canonical and replay PPMs. GPU readbacks run only for this diagnostic.

The diagnostic splits a recording immediately before the game's visibility-test end. The preceding batch contains its normal gameplay draws. With the real canonical test still open, I read its completed sample-count prefix, replay the retained frame three times, and compare the suspended query state and prefix after each replay. When the original test ends, its usual `VisResults` path checks the final numeric count and writes the original guest report once. The game still supplies the test and its report address.

`NGB_VR_RETAIN_EVICT=1` adds cache-retirement stress to those checked frames. It retires their resolved texture images through the normal cache path. Later canonical draws upload new images at the same guest keys, while the retained frame must keep its original versions. This is forced GPU-cache retirement; it doesn't alter guest texture bytes. The reuse log separately counts vertex ranges whose guest bytes changed and texture bindings whose cache versions were retired or replaced.

On 2026-12-01 I ran the gate in Chapter 1 as the separate flat Steam title `NGBFrameVR2`. It used its own state and the existing installed game directory as input. The final gate binary's SHA-256 was `2a3844c5073b4aa7a75ffd7b68f3ec0a6c4bf19b3227f9012f8c1634da2c736c`.

| Measurement | Result |
| --- | --- |
| Canonical frames | 17737, 17738, 17739 |
| Draws per retained frame | 381, 382, 382 |
| Replays | 6 per frame, 18 total |
| Raw picture | 720x480 BGRA, 1,382,400 bytes |
| Different bytes, mean absolute error, maximum error | 0 in every comparison |
| Colour/depth/stencil, feedback and helper baseline | Same hash before and after every replay |
| Guest vertex ranges checked | 369, 370, 370 per frame; 2 overwritten by later replays |
| Retired texture images | 67 per frame |
| Retired/replaced texture bindings | 350, 351, 351 per frame |
| Open guest visibility tests interrupted | 6; tests 634 through 639 |
| Final guest query counts before/after replay | 162/162, 0/0, 162/162, 0/0, 162/162, 0/0 |

I inspected the pictures. They show Ryu beside the Chapter 1 cliff and waterfall, with terrain, water, effects and the health bar intact. The canonical and replay pictures match exactly. The hashes for the three full starting baselines were `a008e78a37b27d9c`, `9c89f1b46d21ae56` and `f67861f417e756c4`. Earlier checks also matched 18 pictures across six frames, but didn't interrupt an active query; those weren't accepted as query evidence.

CTest passed 1/1. I configured and compiled the flat renderer from the pre-change source and the changed source with `NGB_VR=OFF`: all 205 compile commands were identical. The full VR-enabled AArch64 game linked and passed the package ELF checks. These are ownership checks, not stereo or eye-rate evidence.

### Native Camera Boundary

The fixed-function camera is recoverable. `SyncDeferred` copies the draw's view, projection and four world matrices from the guest D3D device (`src/d3d/hle.cpp:87`), and `StateRanges` records them with the draw. They use row-vector D3D order, `World * View * Projection`, with translation at matrix elements 12 through 14. This avoids reading a newer camera from guest memory when an eye frame starts.

The existing dominant-camera selection is useful but isn't an unconditional camera service. It votes among matched perspective fixed-function draws (`threaded.cpp:1765`); draw noting only runs when interpolation is active and the picture count isn't one (`:2049`). The first camera can be the shadow camera. A retained frame needs camera groups from all relevant draws, independently of interpolation matching.

Eye injection must update the fixed-function WVP path, all skinned world-view matrices, projection and view-space lights together (`backend.cpp:4353` through `:4400`). The shader preserves precise position arithmetic for EQUAL-depth passes. Each eye must use one located pose/FOV through matrix construction and submission, with its native camera captured alongside the draws. Alternating runtime FOV and moving-head checks belong at that boundary.

The native camera and fixed-function eye injection are the next round. No eye matrices have been applied to game draws yet.

### Dependencies for Rounds 4 Through 8

Programmable shaders produce Xbox screen-space positions through a different path from fixed function. Their position and camera-dependent outputs still need round 4's treatment, including matching EQUAL-depth overlays. Target-history ownership is needed now even though full eye-dependent effect classification belongs to round 4.

Round 5 still needs guest visibility widening; replay cannot recover culled geometry. Round 6 must sample game-frame pairs at predicted display time while preserving the 60 Hz guest clock. The current interpolation scheduler returns one picture below 118 Hz, so it isn't a 72 Hz XR scheduler. Rounds 7 and 8 still need semantic HUD ownership and frame-latched cinema modes. Skipping screen-space draws alone doesn't isolate the backend's presentation histories.

## Later Rounds

The main open questions are whether every reached programmable shader can be transformed from the game's camera to an eye camera, how to classify eye-dependent render targets, and how to widen game visibility without changing game logic. Later rounds also need to classify target graphs, shadows, water, haze, bloom and temporal history; extract or anchor HUD and menus; and preserve cuts, movies, fades and pauses.

The pure matrices need identity-eye and runtime image checks before they become the renderer's production camera path. A later timing round should compare the 60 Hz game tick with the runtime's 72/90 Hz display periods. Performance choices, including multiview and render scale, depend on measured stereo cost on the Frame. No refresh-rate request or mid-session swapchain recreation belongs in this probe.
