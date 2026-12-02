# Ninja Gaiden Black VR Architecture

2026-12-02

This document records the VR build boundary, OpenXR host and retained renderer. Round 2 owns the consumed draw inputs and frame-start targets. Round 3 redraws the newest completed game frame for both eyes with fresh tracked views on the renderer's Vulkan device.

## Round 0: Build Boundary and Bridge

`NGB_VR` is off by default. CMake rejects it unless `NGB_STEAM_FRAME` and the NV2A Vulkan renderer are enabled. Linux x86-64, Windows, macOS, Android and the flat Frame build therefore don't compile the VR sources.

With `NGB_VR=ON`, CMake builds `ngb_vr_bridge` from `src/vr/bridge.cpp`. The game and renderer link it through `ngb_vr_host`; the probe links the bridge directly. The bridge headers are in `src/vr/bridge.h`; they don't include OpenXR, Vulkan or generated game headers. The Frame probe links this same library.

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
| Recorded work | `gpu::Recorded` stores ordered renderer operations and state; interpolation restores and replays batches. | Owned tapes feed each XR display frame; programmable draw coverage remains. |
| Cameras | The renderer has view, projection and world state; the fixed-function and programmable vertex paths consume camera data differently. | Fixed-function world, skinning and view-space lights use the native camera snapshot. Programmable paths remain. |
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

The flat ownership check waits for replay GPU work before releasing its working targets. The XR path submits both eyes together and rotates two submission slots. Each slot holds immutable image leases until its fence completes. Target retirement uses its own submission serial, independent of the retained game frame number. Working target copies are still allocated per eye. Nothing retains transient descriptor sets or upload-ring offsets as persistent draw resources.

### Flat Ownership Checks

`NGB_VR_RETAIN_CHECK=1` enables the production gate. Use `NGB_VR=0`, `NGB_D3D_THREAD=1`, `NGB_D3D_SYNC_COMPILE=1`, render scale 1 and MSAA 1. Set `NGB_VR_RETAIN_FROM` to a canonical frame number, or set `NGB_VR_RETAIN_TRIGGER` to a path and create that file once gameplay is ready. The trigger is consumed once. The next three frames retain their raw canonical front pictures. `NGB_VR_RETAIN_DUMP` names an existing directory for canonical and replay PPMs. GPU readbacks run only for this diagnostic.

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

I repeated the flat gate after integrating stereo. Frames 17643 through 17645 each had 391 draws, 379 guest ranges and 71 retired texture images. All 18 comparisons again had zero changed bytes and unchanged baselines. Two guest ranges were overwritten; all 360 texture bindings retained their original versions. Tests 584 through 589 kept final counts 164/164, 0/0, 164/164, 0/0, 164/164 and 0/0. The baseline hashes were `644aed174bd091a6`, `1a8224b775a62529` and `ff85a60569aa93b0`. This integrated binary's SHA-256 was `c79f05a607120476280b471ad516c50178a9e6c9a7bbbe069f50b5d7d95f29f2`.

### Native Camera Boundary

The fixed-function camera is recoverable. `SyncDeferred` copies the draw's view, projection and four world matrices from the guest D3D device (`src/d3d/hle.cpp:87`), and `StateRanges` records them with the draw. They use row-vector D3D order, `World * View * Projection`, with translation at matrix elements 12 through 14. This avoids reading a newer camera from guest memory when an eye frame starts.

At seal, the retained frame groups perspective fixed-function draws on the main target by their exact view matrix. It chooses the group with the most consumed vertices or indices. This runs independently of the interpolation matcher. Each draw keeps its own exact view/projection pair; the dominant camera identifies which group gets an eye transform. A hash checks that replay never writes an eye camera back into those native snapshots.

## Round 3: Fixed-Function Stereo

Updated 2026-12-01.

`src/vr/openxr_host.cpp` asks OpenXR to create the renderer's Vulkan instance and device through `XR_KHR_vulkan_enable2`, then uses that same device and queue for the session. The runtime chooses the physical device. I cap the requested Vulkan API at 1.2 because that is the runtime's advertised maximum; the renderer keeps its existing KHR dynamic-rendering and synchronization feature chain. The flat build keeps its original device path.

The waiter performs `xrWaitFrame` and `xrBeginFrame`, then hands the renderer one begun frame token. The renderer consumes it between canonical batches or while idle. It locates both live views at that token's predicted time, acquires and waits for both swapchain images, and replays the newest completed tape twice. No canonical work runs between the eyes. The waiter then calls `xrEndFrame` with the exact poses and FOVs used to draw them. This also keeps a blocking runtime begin or end call off the renderer thread. Vulkan queue access is serialized with the existing queue mutex.

Both eyes share one GPU submission. The runtime accepts submitted Vulkan work which hasn't completed yet, so release doesn't need a CPU fence wait. The eye context's two slots retain texture and baseline image leases until completion. Acquiring both images before either draw avoids leaving half a recording after an image wait failure. Exit drains the begun token, joins the waiter and waits for the device before destroying swapchains. The host never destroys the borrowed renderer device.

`makeNativeEye` applies tracked displacement relative to the first world frame's head origin in the native camera's axes. It keeps the game's camera position, height and angles. It replaces the horizontal and vertical projection with that eye's current asymmetric FOV, retaining native near/far depth. Fixed-function WVP, skinned world-view matrices, normal transforms and view-space lights all use that same pair. The renderer already flips the Vulkan viewport, so this projection doesn't add another vertical flip.

`NGB_VR_WORLD_SCALE` sets game units per metre at startup, default 1. The live setting belongs to later UI work. The guest clock and camera logic aren't paced or replaced. Interpolation is disabled in this XR path; a repeated retained game frame is redrawn with a new pose each display frame.

The measured main buffers are 720x480 at render scale 1 and MSAA 1. Each is blitted to the runtime's 1728x1728 image. A UNORM staging image converts channel order and size, then a byte copy into R8G8B8A8_SRGB avoids applying sRGB encoding twice. This is stereo at the game's render resolution, upscaled to the recommended swapchain size.

The primary target's programmable draws, pretransformed/2D draws and unmatched camera groups are skipped and counted. Their absence is intentional for these rounds. Offscreen passes keep their native camera and render into the eye's private target history. These passes still need the effect audit in round 4. A frame with no supported world draws clears its eyes instead of exposing an older canonical picture. Menus, movies, fades and the HUD therefore aren't a complete headset UI yet. `NGB_VR_MIRROR=1` opts into the original flat presenter for diagnostics; it is off by default.

### Display Cadence

The final Chapter 1 run used the same `c79f05a6` binary as the integrated flat gate. It had no periodic picture readbacks during the cadence measurement. I drove Ryu up the cliff path, then measured between two log markers 37.912 seconds apart.

| Measurement | Result |
| --- | --- |
| Stereo display rate, 19 log windows | Mean 72.006 fps; range 71.94..72.09 |
| Predicted display step | 13.889 ms |
| Additional predicted-time gaps in that window | 0 |
| GPU time for both eyes, 2760 completed pairs | Mean 3.140 ms; maximum 3.556 ms |
| Game rate, 74 half-second windows | Mean 59.986 fps; range 59..61 |
| Largest game frame time in those windows | 25.3 ms |
| Typical per-eye draw coverage on the path | 240 stereo, 11 programmable skipped, 8 screen-space skipped, 0 unmatched camera |

The whole run ended after 21400 XR frames with 13 predicted-time gaps: 3 before the measured window, near asset reads, and 10 after the deliberate swapchain readback. Those are application prediction gaps, not the compositor's reprojection counter. The steady window met 72 Hz without another gap; the full run wasn't gap-free. The host ended the session and retained the renderer device until process exit.

The flat Chapter 1 baseline held 60 game fps at scale 1 and MSAA 1. Stereo keeps that guest cadence here without changing vblank pacing. A synchronous fence per eye and a runtime begin on the renderer thread had stalled canonical progress in the first integration. Pair submission and the begun-token handoff removed those waits from the ordinary replay path.

### Swapchain and Pose Checks

`NGB_VR_CAPTURE_TRIGGER` names a one-shot file, and `NGB_VR_CAPTURE_DIR` an existing directory. The host latches and consumes the request once, before either eye, and reads both real XR swapchain images back as PPM. Sidecar text records the retained frame, exact FOV/pose, native camera and draw classification counts. Convert the PPMs to PNG with Pillow for inspection.

`NGB_VR_FREEZE_FILE` holds the next completed tape while canonical rendering continues. It also retains that tape's canonical front picture. With `NGB_VR_DESK=1`, `NGB_VR_POSE_FILE` accepts `yaw_degrees pitch_degrees identity` for a capture. The diagnostic pair is captured from the acquired images, then both images are redrawn with the original live views before release. Synthetic views never reach the compositor. The desk guard stops on focused controller input. This is a capture diagnostic, not a head-pose override for play.

Chapter 1 frame 13717 drew 459 supported world draws per eye. It skipped 12 programmable draws and 8 screen-space draws, with no unmatched camera group. The pictures show Ryu, the cliff, water and waterfall from the same retained frame. The HUD is absent from stereo and present in the identity reference. The wider FOV exposes edges of the guest's original visibility; it doesn't add culled geometry.

| Image check | Result |
| --- | --- |
| Identity eyes | Byte-identical left and right |
| Identity versus linearly resized canonical | Mean absolute error 0.1286/255; maximum 1/255 |
| Stereo correspondence after FOV rectification | 475 matches; 99.58% positive left-minus-right disparity; vertical RMS 0.449 px |
| Near ground / distant cliffs | Median disparity 19.30 / 5.79 px at a common 600 px focal length |
| Capture-only yaw +15 degrees | Scene shifts right; median rotation reprojection error 0.926 px across 303 inliers |
| Capture-only pitch +15 degrees | Scene shifts down; median rotation reprojection error 0.630 px across 416 inliers |
| Repeated neutral pose, same FOV | Identical picture and feature positions |
| Repeated neutral pose, FOV changed by 0.02033 degrees | Left: median 0.435 px, p95 1.453 px, 1030 inliers. Right: median 0.480 px, p95 1.831 px, 730 inliers. No flip |

The image measurements use SIFT ratio 0.65, a 1.2 px vertical epipolar tolerance for stereo, and a 3 px rotation reprojection tolerance for pose comparisons. Near ground is below y=1120 and distant cliffs span y=450..850 after rectification to a 1728-square image with focal length 600 and centre (864,864). Identity uses OpenCV linear resizing. The frozen pose pictures and their sidecars are sufficient to repeat those checks; no game data is in the repository.

The image-check binary's SHA-256 was `d03d85de48834fca9e4debd88fb74dea025e193ab3cf1234e61223c3303b1097`. The final binary adds a mutex around the XR wake notification so it can't be lost between the renderer's predicate check and sleep. Its Chapter 1 swapchain pictures were checked too.

To reproduce the image measurements, capture a frozen neutral pair, identity pair, +15-degree yaw and pitch pairs, then three neutral repeats. Keep their sidecars beside the images. The comparison accepts PPM or PNG and needs numpy and opencv-python:

```sh
python tools/vr/compare_captures.py --neutral /path/to/neutral --identity /path/to/identity --yaw /path/to/yaw --pitch /path/to/pitch --repeat /path/to/repeat1 --repeat /path/to/repeat2 --repeat /path/to/repeat3
```

For this scene, a pass means identical identity eyes, maximum canonical resize error at most 1/255, positive disparity in at least 95% of accepted correspondences, greater near-ground disparity, pose reprojection medians below 1.5 px, and repeat p95 below 2 px. Same-pose/same-FOV repeats should be byte-identical. The tool prints measurements rather than hiding rejected feature matches.

### Dependencies for Rounds 4 Through 8

Programmable shaders produce Xbox screen-space positions through a different path from fixed function. Their position and camera-dependent outputs still need round 4's treatment, including matching EQUAL-depth overlays. Target-history ownership is needed now even though full eye-dependent effect classification belongs to round 4.

Round 5 still needs guest visibility widening; replay cannot recover culled geometry. Round 6 must sample game-frame pairs at predicted display time while preserving the 60 Hz guest clock. The current interpolation scheduler returns one picture below 118 Hz, so it isn't a 72 Hz XR scheduler. Rounds 7 and 8 still need semantic HUD ownership and frame-latched cinema modes. Skipping screen-space draws alone doesn't isolate the backend's presentation histories.

## Round 4: Sharp Eyes and Programmable Stereo

Updated 2026-12-02.

I draw primary eye colour and depth at the runtime's 1728x1728 recommendation. The guest still renders its canonical picture at 720x480. The eye's asymmetric projection comes from the same located view used for submission; changing raster density doesn't change that camera. Identity captures deliberately keep the canonical dimensions before the final swapchain transfer.

The first Chapter 1 check held 71.997 stereo fps (71.89..72.10 across the log windows), with no added predicted-time gaps over 39.627 seconds. Both eyes used 6.200 ms GPU on average and 7.501 ms maximum over 2880 pairs, compared with round 3's 3.140 ms average. I kept the full recommended size because it leaves room inside the 13.889 ms display period. Startup and deliberate readbacks are outside this steady measurement.

I inspected both 1728-square swapchain captures beside the waterfall. Rock edges, Ryu and the falling water have finer detail than the old 720x480 eye targets. Frame 15428 contains 459 supported world draws, 12 programmable draws still awaiting stereo treatment and 8 screen-space draws. The identity eyes match exactly; against the resized canonical picture their mean error is 0.128628/255 and maximum 1/255. The host checks and AArch64 package ELF checks passed.

`NGB_VR_INVENTORY_DIR` writes each reached programmable shader and its first draw's constants and matrices, including warm-cache hits. The first run reached three programs. Their position constants match the retained camera's VP or WVP within 0.000006. The rest of this round covers those programs and the resolved target graph.

### Position and Scene Inputs

I capture the complete homogeneous position before the verified Xbox viewport MUL/RCC/MAD suffix. This isn't the first reciprocal in the program. The analyzer follows paired instructions, temporary aliases and the actual reciprocal lane, including an interleaved RCC in R1.y alongside a screen-coordinate RCP in R1.x. Unknown suffixes and incomplete positions get a reason in the log.

The retained c96..99 matrix must match that draw's captured VP or WVP. The eye variant applies `ClipGame * inverse(ViewGame * ProjectionGame) * ViewEye * ProjectionEye`, without dividing by W. The inverse uses double precision. The eye camera and projection come from one located view for the whole eye frame, and the camera cache resets at each replay. Identity uses the same new position path with an exact identity correction and the native viewport. Host checks exercise moving poses and alternating FOVs across the near and eye planes.

I leave mesh UVs, light-space shadow coordinates and lighting instructions alone. The two scene-copy programs have a separately proven clip-to-screen expression: divide by the captured position's W, add c120, then multiply by c121. Only a resolved eye-dependent input with that expression gets current-eye pixel coordinates. Its bump displacement still runs afterwards. The observed offsets are (1,-1), scales (0.5,-0.5), and fog is a constant c119 output. An unrecognized camera or scene-coordinate expression is skipped explicitly rather than sampling a canonical picture.

Eye vertex and pixel variants have separate pipeline keys. Replay must select those pipelines instead of the cached canonical pipeline; runtime assertions check both keys. New eye variants compile before use. Shader recipes for the flat cache stay unchanged.

| Program Hash | Capture Instruction, Zero-Based | Reached Use and Treatment |
| --- | --- | --- |
| `2d06bef9a89d2cc1` | 7 | Shadow projection. Correct the position; retain the light-space T0 coordinates. |
| `73ad4eab5fc8809f` | 13 | Shadow geometry with interleaved viewport work. Correct the position; retain light-space sampling. |
| `f5969e6e4a12521d` | 130 | Long lit/skinned program in the Chapter 1 opening. Correct the position; retain mesh UVs and lighting. |
| `b334cdcb63842f41` | 9 | Dojo scene-copy/bump effect. Correct the position and the proven T1/T2 screen mappings when they consume scene targets. Preserve T0 and bump displacement. |
| `93b7eb39b424aa5d` | 6 | Brief combat effect with separate RCP/RCC lanes. Correct the position and proven T1 mapping; preserve ordinary T0/T2 UVs. |

All five reached families passed the production analyzer using the inventory's original tokens. The last combat run logged both scene-copy families as stereo, with no unsupported programmable draw. This inventory describes the areas reached, not every shader on the disc. Inventory files contain game-derived tokens and remain local.

### Target Ownership

The retained frame now records resolved draw inputs and copy edges. Primary world targets and verified main-camera draws seed the eye-dependent set. Dependence travels forward through texture consumers and copies. Light-space shadow maps and independent data producers retain their native camera; sampling them doesn't turn their producers into scene targets.

Each replay creates its own targets, tagged with eye and retained-frame generation. Binding checks reject a target from another replay context. Scene-dependent baselines start cleared, without canonical colour, depth or feedback. Copies and actual draws mark current-eye writes. A consumer of unwritten scene history is skipped as `previous-camera-input`. Presentation glow and quick-menu histories start empty too. Full-screen scene composites and veils cover the complete eye raster; fixed-function haze uses the actual raster width and height. Copies scale their two axes separately.

On the lighter Chapter 1 path, all 11 previously skipped programmable draws now render. The final waterfall capture has 471 stereo draws, including 12 programmable draws, with 5 eye-space composites, 17 independent light/data draws and 7 HUD draws skipped. The sharp-eyes milestone in this same waterfall view had 459 stereo draws, 12 programmable skips and 8 screen-space skips. In the final dojo combat capture, there are 269 stereo draws, including 22 programmable draws, 5 composites, 17 independent draws and 73 HUD/mission-text skips. Both scenes have 8 eye-dependent targets, no temporal-input skip and no unmatched camera group. Counts vary with animation and effects.

Every skipped or native-camera classification has an `[xr-draw]` reason and target/shader identity. Ordinary logs deduplicate repeated classifications; a diagnostic capture lists every such draw and its resolved target inputs. Menu transitions also reached previous-camera inputs, which are deliberately omitted. HUD ownership and temporal history across camera changes remain separate work.

### Round 4 Evidence

I checked both acquired swapchain pictures for Chapter 1's cliff and waterfall, then Path of the Master Ninja, Phase 1, in the dojo. The latter shows combat, floor reflections, projected shadows and torch glow in both eyes. I reached it with scripted host-pad input and a private settings copy with missions unlocked. Neither test wrote to the flat title's state or installed game data.

The final Chapter 1 waterfall check averaged 72.007 eye fps over 39.710 seconds, with no added prediction gaps and 6.804 ms GPU for both eyes (maximum 8.037 ms, 2880 pairs). The game averaged 59.000 fps, with half-second windows spanning 53..64; its 60 Hz clock is unchanged. An earlier, lighter path view averaged 59.974 game fps and used 5.771 ms GPU for both eyes. The final combat check averaged 72.004 eye fps over 40.187 seconds, with no added gaps and 5.029 ms GPU (maximum 7.406 ms, 2880 pairs). The game averaged 59.949 fps. I kept 1728x1728 because both fit the 13.889 ms display period; round 3 used 3.140 ms for both 720x480 eyes.

These are steady windows without readbacks. The combat run had 4 prediction gaps before its window during startup/asset loading, none added in it, and 112 later around diagnostic captures. A prior combat measurement caught one additional gap while enemy assets were still loading. The final Chapter 1 run likewise had 3 gaps before its window, none in it, and 104 later around readbacks. Neither whole run is gap-free. These are application predicted-time gaps, not compositor reprojection measurements.

Identity eyes are byte-identical. Mean absolute difference from the resized canonical picture is 0.127641/255 in Chapter 1 and 0.129819/255 in combat, with maximum 1/255 in both. The check now includes programmable geometry. Chapter 1 has 2359 accepted stereo correspondences, all positive, with 0.173 px vertical RMS. Its near/far disparities are 18.453/5.905 px. Same-FOV repeats are identical; changed-FOV repeat p95 is 0.470/0.498 px. Combat stereo has 727 accepted correspondences, all with positive disparity, and 0.222 px vertical RMS after FOV rectification. Near floor disparity is 18.951 px against 9.558 px in the upper wall region. Same-FOV repeats are byte-identical. Alternating FOV changes of about 0.020 degrees give repeat p95 residuals of 0.614 px left and 0.676 px right, without a flip. Capture-only yaw and pitch move in the expected directions; no synthetic pose is submitted.

The captures are local and not in the repo: `chapter-final/cap/xr-102848583451686-{left,right}.png` for Chapter 1 and `verify/cap/xr-102437680238341-{left,right}.png` for combat. Each run keeps camera sidecars, image measurements, inventory and timing markers. The identity prefixes are `xr-102858639015739` and `xr-102447735805524`. `tools/vr/compare_captures.py` reproduces the picture checks. Its upper-region label says Distant Cliffs; that region is a dojo wall in the combat check.

To repeat the source checks, configure and run `tools/vr` as above. The two host tests cover the bridge, the production shader translator and analyzer, scene-coordinate preservation, and homogeneous near-plane behavior. `ngb_vr_program_checks <inventory/*.txt>` feeds reached shader tokens back through the same analyzer. No game tokens belong in the test source.

The final source checks passed 2/2. With `NGB_VR=OFF`, all 205 compiler commands are byte-identical to `a9c5631`, and the complete flat Frame game builds. The comparison uses the same source/build paths and toolchain, swapping only the changed tracked source files in a private build copy. The flat title was not reinstalled.

## Round 5: VR Visibility Set

Updated 2026-12-02.

The game culls map pieces to its own camera, so turning your head used to show holes where the ground should be and leave out cliffs, trees, a fence and a dojo wall. The VR title now draws those pieces from a second, VR-only set. The native frame keeps its own visibility, counts, capacities and storage exactly as the flat game has them.

### How It Works

Observers go into build-local copies of five generated files (`tools/vr_observers.py`, wired up only when `NGB_VR` is on). They're void calls that take guest registers and memory by value:

| Hook | What It Records |
| --- | --- |
| `1CAD3C`, after the map piece test in `001CACA0` | The record, piece, group, native result and depth, plus copies of its world matrix and the published view and projection |
| `1CB00D`, after each child part test in `001CB110` | Which parts the native frame rejected |
| `308D00`, `308D2F`, `308D1D`, `308D69` in the bucket walk | Bucket begin and end and each queued node, so extras go in the native draw order |
| `1CA7D9` in `001CA790` | The map frame boundary |
| `36E139`, `36E146` | The RNG state address, for the audit only |

At each bucket I decode the rejected parts myself (`src/d3d/vr_visibility.inc`): the mesh's vertex stream, its double-buffered dynamic stream, indices or push-buffer indices, render states, texture stages, material and the record's lights as `317DC0`/`318000` convert them. I never run a guest callback. Each decoded draw goes to the backend with `RetainExtra`, which records it in the retained frame as an extra draw with its own bounding sphere and its parent's. Nothing in that path writes guest memory; the candidates, pending packets and extra draws are host vectors.

When an eye replays the frame, an extra draw is admitted if its sphere and its parent's sphere touch either eye's frustum. Both frusta come from that eye frame's located views, the same fov and pose the draw uses. The flat window and the identity diagnostic never draw extras, so identity parity is unchanged. With `NGB_VR_VISIBILITY_COMPARE=1` every natively visible piece is decoded too and compared with the draw the game actually made. Chapter 1 and the dojo decoded 18,152 native draws with no mismatch.

It's on by default in the VR title. `NGB_VR_VISIBILITY=0` turns the whole set off and `=observe` keeps the observers and comparison without drawing anything.

### What Stays Native

Only the map piece path is widened. Callers of `001CB730` that mix update and draw keep native behaviour: `1A11EA`, `1A4D30`, `1AAB9C`, `1AC68F`, `19B178`, `1CA8D5`, `1CAB9F`, `1CB1A4`, and the `00311AF0` returns at `19BB26`, `1A616E`, `1A674E` and `24D9BD`. Each native rejection there is counted as `native-only-<pc>`. `1CA8D5` is the outer queue for characters and objects, so an enemy behind you still isn't drawn; the dojo fight logged up to 45 of those a frame. The decoder also leaves out, and counts, pieces with an applicable material override (up to 52 a frame in Chapter 1), fades (up to 14), texture transforms (up to 16), material scripts, vertex blending, programmable materials, target textures and a few malformed inputs. `RetainSeal` logs its own omissions every 120 frames as `[vr-vis-backend-omitted]`. Culled records carry the same light lists as visible ones; I checked every candidate's list at three points in Chapter 1.

### Guest Parity

Two independent runs can't be compared frame by frame here. Two flat runs of the same scripted dojo session already part ways at game frame 564, and a flat and a widened Chapter 1 run at frame 1168, even with the game's `srand` seeded to the same test value in every run. Pad timing, loading and lag frames move the game too, and the RNG is only one of the diverging inputs. I dropped the test seed hooks so the build has nothing that writes guest state.

So the proof is paired inside one run. With `NGB_VR_GUEST_AUDIT=<file>`, every frame writes the queue counts (`BCD2F0`..`BCD2FC`), `C05E38`, `C05E3C`, the node pool's next pointer `954724`, the RNG state, a hash of the effect tables and a hash of the render-list storage (both queues, the whole node pool with its bucket heads, the counters and the published camera). While `<file>.on` exists, each VR hook snapshots all of that on entry and compares it on exit, and every emission writes its before and after rows to `<file>.native` and `<file>.wide`. The guest only runs between hooks, so if no hook changes that state, the game follows the path it would have taken without the VR set.

| Run | Audited Frames | Hook Boundaries | VR Draws | Changes | Emission Rows |
| --- | --- | --- | --- | --- | --- |
| Chapter 1, walk and attacks | 8,872 | 790,848 | 170,440 | 0 | 42,739, identical |
| Dojo, Phase 1 combat | 6,453 | 675,369 | 145,736 | 0 | 8,701, identical |

The audit slows the game while it's on, so the cost numbers below come from a separate run without it.

### Evidence

I froze each run on one retained frame and captured both eyes at yaw 0, 45, 90, 135 and 180 and pitch +45 and -45, once with the extras hidden and once drawn. `tools/vr/compare_visibility.py --run <dir>` checks that each pair used the same retained frame, camera, fov and pose, then measures the change.

In Chapter 1 every angle except looking down gains world. At yaw 90 and 135 a hole in the ground by the water, where the background showed through as a red and white smear, fills with water and rocks, and trees and a far cliff appear (166,468 and 155,177 changed pixels in the left eye). Pitch +45 adds the cliff-top bushes and trees (226,577) and yaw 0 adds the wooden fence above the waterfall. Pitch -45 is unchanged because nothing there was culled. In the dojo yaw 135 and 180 add the wall behind you, which natively showed the next room through it (263,111 and 122,652); the other angles were already complete.

Repeated captures at each alternating fov (plus and minus 0.01 degrees) are pixel-identical in both scenes, with no period-two movement. Identity eyes match each other exactly and the canonical picture within 1/255 (mean 0.129383 in Chapter 1, 0.133369 in the dojo).

The pictures are local and not in the repo: `r5-chapter/` and `r5-dojo/` (raw captures in `cap/`, `sequence.txt` naming each, audit files beside them) and side-by-side PNGs under `review/r5-chapter/` and `review/r5-dojo/`.

### Cost

Chapter 1 beside the waterfall, unfrozen, with the set switched on and off every 30 seconds (`NGB_VR_VISIBILITY_OFF_FILE`, test only), two windows each:

| | On | Off |
| --- | --- | --- |
| Game fps | 60.01 | 60.01 |
| Eye fps, missed | 72.00, 0 | 72.00, 0 |
| GPU, both eyes | 6.324 ms | 6.065 ms |
| Replay CPU per eye | 2.601 ms | 2.129 ms |
| VR set on the game thread | 1.178 ms | 0 |
| Stereo draws per eye | 364 | 292 |

That's 137 extra map draws for 0.26 ms GPU, well inside the 13.889 ms period and in line with round 4's 5 to 7 ms. The frozen captures measured the same way: 7.030 against 7.197 ms GPU in Chapter 1 and 4.745 against 4.754 ms in the dojo, both at 72 eye fps with no missed frames.

The host checks pass 2/2, including the new sphere test and an alternating-fov case that checks visibility and drawing share one fov snapshot. With `NGB_VR=OFF` all 205 flat compiler commands are byte-identical to `cbcc46c`.

### Guest Boundary Trace

The native camera path is `0003FA50` followed by `00042690` and `00311510`.
It publishes the view at `977CE0`, projection at `977D20`, and FOV at `977E30`.
I can't widen that global camera without changing script and targeting tests.
`00311AF0` and `00311D10` both have callers in the script-condition dispatcher
`00011840`; `00311AF0` also gates the targeting raycast at return PC `1510F2`.

`001CB730` is the main render-bound predicate. It transforms a local sphere
through its object matrix and the native view, writes native camera Z through
optional EDX, then tests near, far and side bounds. The depth output is needed
even for a rejected draw. Its confirmed render-list callers return to
`1CA8D5`, `1CAB9F`, `1CAD3C`, `1CB00D`, `1CB1A4` and `19B178`.
The map path is `001CACA0`: it consumes the 0x54-byte map-piece records registered
by `00307F40` and `00307FD0`, then queues their parts. Registration selects loaded
chunks and piece indices without a camera test.

There are further draw-bound checks in `001ABF10` (return PC `1AC68F`) and
`00311AF0` (return PCs `19BB26`, `1A616E`, `1A674E`, `24D9BD`). Three other
`001CB730` callers, at return PCs `1A11EA`, `1A4D30` and `1AAB9C`, run
once-per-frame callbacks before their draw callbacks, so they stay native.

The apparent render-only boundary has feedback into later guest work:

| Guest State | Producer and Consumer |
| --- | --- |
| `BCD2F0`, outer queue count | `001CA870` increments it after visibility admission and rejects at `0x180`. Records start at `8C2558`, with a 24-byte stride. |
| `BCD2F8`, part queue count | `001CA870`, `001CACA0` and `001CB110` allocate from `8C1558`, with a 16-byte stride and a `0x100` limit. |
| `BCD2F4`, `BCD2FC`, prior counts | `001CA790`, at `1CA7DE`, copies the current counts here before resetting them. |
| Effect generation | `0005A7F0`, at `5B308` and `5B329`, tests both prior counts and can skip a block containing effect allocation and random generation at `5B422`. |
| Effect lifetime | `000F8F10`, at `F8F9C`, tests the prior outer count against a record threshold, can clear its timer at offset `0x18`, then enters `000FA140` at `F8FD4`. |

This is why the VR set can't just accept rejected draws in the native lists.
Accepting every rejected draw changes that feedback before a queue fills.
Decrementing a counter after an extra draw isn't safe either: these counters
also select storage, and admitting a parent exposes child traversal that the
native frame never performed. Reusing a slot would overwrite an earlier render
record. So the native lists keep their own accounting and the VR set has
separate storage.

The other render capacities on that path are `C05E38` against `0x200`,
`C05E3C` against `0x400`, and the node pool at `950A78`, whose next pointer is
`954724`. `render_list.c` extends allocation through `00308BF0` by 4096 nodes,
but the game's inlined allocators still stop at 768. The VR set never takes
a node, and it never replaces a piece the native frame dropped for capacity:
only a frustum rejection gets an extra draw.

To reproduce the trace, generate the player's source and inspect the functions
above in `recomp_0004.c`, `recomp_0008.c`, `recomp_0014.c` and `recomp_0016.c`.
Search all generated files for `BCD2F0`, `BCD2F4`, `BCD2F8`, `BCD2FC` and calls
to `001CB730`, `00311AF0`, `00311D10`, rather than limiting the search to the
camera builder. Keep the generated source outside Git.

## Round 6: Predicted-Time Presentation

Updated 2026-12-02.

The world used to move in 60 Hz steps shown 6 of every 5 refreshes: each display frame redrew the newest retained game frame, so one refresh in six repeated a frame. Now each display frame shows the game a short delay behind its predicted display time, part of the way between two retained frames. The guest isn't paced or changed. The vblank clock, audio and input are the flat game's.

### How It Works

Every `Present` the title records carries `nv2a_vblank_us`, the monotonic time of the vblank its frame was made in, and the retained frame keeps it. The renderer keeps the newest frame and the four before it. Once per display frame, in the scene query before any target is drawn, `PresentClock` (`src/vr/bridge.cpp`) turns the predicted display time into a game time. XR time here isn't the monotonic clock (it sits about 3.9 s off), so the offset is learned from the monotonic time the wait returned, keeping the earliest return. The delay follows how late new frames actually become available: the worst of the last 180 frames, plus their spacing, less a display period, plus 3 ms. It rises at most 1 ms a frame and falls 0.1 ms a frame, and a frame more than 60 ms late counts as a stall and never raises it. `pickPresent` then picks the two frames either side of that game time and one fraction, for both eyes, the HUD and the scene latch. It never extrapolates: past the newest frame it shows the newest, before the oldest the oldest.

The pair is matched with the flat interpolation's own `Match()`, run at seal against the frame published before. The eyes are built from the main camera part of the way between the two frames' cameras (`LerpMatrix`, the place along the line and the turn along the arc). Each draw keeps its own camera as the source of its correction, so a programmable draw maps through its own exact VP inverse into the shown camera (`RetainShowCamera`). Fixed-function draws lerp their worlds, texture scrolls and texture factor. CPU-moved meshes (Ryu's cloth) lerp positions and normals from the two frames' own copies, handed to the backend for that draw (`RetainVertices`); Chapter 1 lerped 234,646 such draws with none missed. Vertex shader draws stay as drawn, since their constants carry their own camera.

The newer frame is shown as drawn, still with fresh head poses, when the pair crosses a cut (round 8's mark), a scene change, the cinema, a dropped or frozen tape, or when `Match()` rejects it. HUD, panel and cinema are still drawn once per game frame from the shown frame.

`NGB_VR_INTERP=0` turns it off. `NGB_VR_INTERP_OFF_FILE` switches it off while the file exists, for A/B runs in one session. `NGB_VR_CADENCE_LOG` writes the shown frame, pair, fraction, delay and camera place and forward for every display frame. `NGB_VR_INTERP_FRACTION_FILE` forces the newest pair to a fixed fraction (test only).

### Cadence

Chapter 1, one run, the shown camera's step from one display frame to the next while Ryu walks and the camera turns. A step under a tenth of the local mean counts as a repeat. `cadence.py` repeats this from the cadence log.

| Chapter 1, 72 Hz | Interpolation off | On |
| --- | --- | --- |
| Moving, repeated frames | 29.9% of 588 | 3.7% of 1548 |
| Moving, step spread (median CV) | 0.707 | 0.297 |
| Turning, repeated frames | 18.9% of 456 | 5.7% of 1380 |
| Turning, step spread (median CV) | 0.450 | 0.306 |

Off, a sample window reads 1.71, 1.53, 0, 1.37, ... 0, ...: a dropped step every five or six refreshes. On, 81% of world display frames blended two frames, 10% found no newer frame yet and 8.5% fell before the oldest kept one. Those are what's left of the repeats. The delay ran 20 to 98 ms, median 44 ms, so game motion trails the display by about that while head tracking stays fresh. The renderer's frame arrival jitters by more than a game frame here, which is why the delay is that long.

A capture blended at fraction 0.39 (`r6-chapter/blend-0.39-eyes.png`) shows Ryu, his cloth and the cliff whole in both eyes, nothing doubled or torn. Ten live captures landed on blended frames. Captures at the cutscene and pause transitions all showed the newer frame as drawn (`from=0` in `[xr-interp] capture`), and the log shows no blend across any scene change.

### Cost and Parity

GPU for both eyes and the HUD averaged 6.77 ms in Chapter 1 play, against round 8's 7.1 to 7.4 ms; nothing new runs on the GPU. Eye fps in play averaged 68.9 with 256 missed over the stretch, against round 8's steady 72; that window included captures, a freeze and a pause.

Game time isn't clean yet. In the same run the game averaged 57.5 fps with interpolation off and 53.5 fps with it on in the comparable walking windows, and run 2 showed the same direction. Matching, vertex copies and per-draw lerps run on the renderer thread, which also executes the game's batches, so that time can hold the guest's GPU progress up. The guest's clock and code aren't changed; it's renderer-thread contention. Round 8's capture run had 53.5 fps in the same stretch, so captures cost too, and I haven't separated the two. The dojo comparison run didn't reach the fight (its menu path stopped on a panel), so there's no combat cadence or flat-vs-VR frame count yet. Audio played to SDL's dummy device into a WAV with no problems logged; I didn't compare it to a flat run.

### Menus

Start in Chapter 1 play opens the game's own pause menu, a full opaque screen, so it goes on the panel with black around it, as the flat frame shows (`r6-chapter-run1/review/xr-119403312088934-review.png`). With `quick_menu_scale = 100` in the test title's settings, D-pad Up opens the Quick Menu over the world: the panel shows the game's blurred picture over the dimmed stereo world (`r6-chapter-run2/review/xr-120016284958626-review.png`). The Quick Menu's own cards were missing from the panel; the correction pass below fixes that. The save statue and the shop aren't reached by these scripts.

### Correction Pass

Updated 2026-12-02, same day. The first pass cost game frames and its delay was too long for a combat game, and the Quick Menu's cards were missing from the panel.

`NGB_VR_INTERP_OFF_FILE` now switches the whole path off from the next frame, noting and matching included, so its A/B windows compare against round 8's renderer exactly. The renderer-thread work got cheaper. Both eyes share one set of lerps per display frame, and each draw only lerps the worlds it uses. Fixed-function draws no longer copy all 192 shader constants when noted. Vertex shader draws get match keys of their own, since they're never lerped, so `Match()` skips their constant comparisons. The CPU-moved meshes' bytes move into the frame rather than being copied, and their lerped buffers are reused. The delay now follows the 95th percentile of recent lateness instead of the worst, so a rare hitch repeats a frame rather than delaying every frame.

Clean A/B runs in Chapter 1, no captures or other diagnostics, the same walk and turn pattern in alternating 15 s windows (`ab.py` runs them):

| Chapter 1 | First pass, on | First pass, off | Correction, on | Correction, off |
| --- | --- | --- | --- | --- |
| Game fps, steady windows | 54.3, 57.2, 58.2 | 56.9, 52.4, 57.3 | 56.9, 58.7, 59.4 | 60.0, 59.9 |
| Eye fps, missed | 72.01, 0 | 72.00, 0 | 72.01, 0 | 72.00, 0 |
| Moving frames repeating a step | 3.7% | 21.3% | 3.9% | 19.6% |
| Renderer-thread replay per display frame | 8.2 ms | 6.2 ms | 7.0 ms | 6.0 ms |

The first window after the load into play (42 to 49 fps either way) isn't in the steady figures. Noting costs about 15 ms and sealing about 34 ms per second of play. The flat title held 60 fps in this stretch in round 3; I didn't rerun it.

Where the lateness comes from, per frame, from its vblank to the first display frame that could show it: the guest takes 5.6 ms median (p90 6.5) to record its present, the renderer 4 to 8 ms to seal it, and waiting for a display frame up to 10 ms. In steady play that adds to about 20 ms at p90. The renderer part spikes to 30 to 45 ms in some interpolated windows, which is renderer-thread contention, not the guest. Captures added more in the first pass.

The delay still isn't down to a game frame plus a few ms. It reached its floor of about 25 ms (p10) in calm stretches, but the median over the run was 70 ms, because the renderer spikes raise it quickly and it comes down 0.1 ms a frame. A delay near 25 ms is what the steady lateness needs; holding it there needs the renderer spikes gone, or a faster way down at the cost of more repeated frames after each hitch.

Quick Menu: `RetainPanelQuick` draws the Quick Menu's cards onto the panel's copy of the frame once that frame's quick state is in use, as the flat presenter does in `Present`. The panel now matches the flat frame, cards included, over the dimmed world (`r6-ab/review/xr-122493215365456-review.png`).

### Matching Worker

Updated 2026-12-02, same day. The renderer thread that runs the game's batches now does no more with interpolation on than off. For each canonical draw it only copies the state the matching reads (`VrNote`) and, for a CPU-moved mesh, its vertices, which exist only then. At seal it hands the frame's notes to a worker thread (`VrWorker`). The worker builds the draw keys, runs `Match()` and fills the frame's `VrPairData`, then marks it ready. The worker owns everything `Match()` reads and writes in the VR title; the flat interpolation that shares those members never runs there. A display frame only blends a pair whose data is ready; otherwise it shows the newer frame as drawn (`matching` in the log, 1.5% of world frames).

The delay now follows the 95th percentile of the last 60 frames (a second) and comes down 0.6 ms a frame, so it's back within a second or two of a hitch. The game runs about 4% slow in the headset while it comes down.

Same clean A/B in Chapter 1 as above:

| Chapter 1 | On | Off |
| --- | --- | --- |
| Game fps per window | 59.5, 58.7, 57.0, 57.2 | 58.8, 58.1, 57.8 |
| Game fps overall | 58.10 | 58.23 |
| Eye fps, missed | 72.00, 0 | 72.00, 0 |
| Renderer replay per display frame | 6.96 ms | 7.22 ms |
| Moving frames repeating a step | 2.7% | 25.4% |

The renderer thread's own share is now about 3 ms a second of noting and under 1 ms of sealing; the worker spends about 25 ms a second matching.

The delay target isn't met. Its median was 55 ms (p25 28, p75 75, p10 26); it was at or under 30 ms 27% of the time and under 40 ms 39%. In steady play a frame's lateness is about 6 ms in the guest, 3 to 8 ms in the renderer and up to 10 ms waiting for a display frame, which needs a delay of about 25 ms. But 66 of 124 two-second windows had a renderer hitch over 20 ms, with interpolation on or off; the game itself dips to 43 to 48 fps in those windows either way. Each hitch raises the delay for a second or two. Keeping it near 25 ms through them would mean repeating frames at every hitch instead. The hitches are the next thing to find, not more estimator tuning.

## Round 7: HUD Layer

Updated 2026-12-02.

The game's 2D used to be dropped from the eyes. It now has its own transparent layer, a quad that sits 1.5 m out, about 40 degrees wide at the game's 16:9 shape, and follows head yaw and pitch but never roll. Nothing of it is drawn in the world eyes, so there's no depth fight inside the eye pictures and the world is the same with the layer on or off.

### What Goes on the Layer

I classify every draw once, when the retained frame is sealed, because only then is the whole frame known. A screen-space draw is one on the main target that is neither programmable nor drawn with the main fixed-function camera.

| Screen-space draw | Layer | Reason in the log |
| --- | --- | --- |
| After the frame's last main-camera draw | HUD | `after-last-world-draw` |
| Before it, on the same box as a HUD quad of the frame before (the Karma figures, #219) | HUD | `repeats-a-hud-quad` |
| Before it otherwise (mist, spray) | Skipped in the eyes | `before-last-world-draw` |
| Reads a render target, or covers 85% by 75% of the screen | Skipped in the eyes | `reads-a-target`, `covers-the-screen` |
| Full-screen veil over a world frame | Eyes, both full views | `full-eye-veil` |
| Any of them in a frame with no world camera | HUD, fades included | `2d-screen-no-world` |

That's the flat renderer's own rule (`last3d_` in `backend.cpp`: the HUD is drawn after the 3D) applied to a complete frame instead of guessed per draw. Chapter 1 on the cliff path puts all 7 of its screen draws on the layer, the dojo fight all 71 (health, Ki, Karma, Combo, Kill and Time), and neither has anything left as `unclassified-screen-draw`. Round 4 skipped those same 7 and 73 as `hud-or-unclassified-screen-draw-round-7`. Every classification goes into `[xr-hud] frame=...` every 120 frames and `[xr-draw] ... treatment=hud-layer reason=...`.

### How It's Drawn

When the host sees a new retained frame, it acquires the HUD swapchain image along with the eyes and asks the renderer for eye 2 first. The renderer replays the same tape twice with only the HUD draws admitted, once with the main target and the game's own frame-start clear forced to black and once to white. Where the game blended source-over, black is `a*C` and white is `a*C + (1-a)`, so `a = 1 - (white - black)` and black is already premultiplied. The game's alpha channel is never read. A small pass turns that into colour premultiplied in linear light and re-encodes it, because the compositor decodes the sRGB swapchain before it blends. The HUD pass records in the same submission as the two eyes, so the eyes' texture leases cover it.

The swapchain is 720x544: the 720x480 layer on top and the Bow Crosshair picture in the 64-pixel strip below. The HUD passes force the console's 16:9 layout (`hud_shape` 0.75), so none of the flat port's window-shape re-layout applies. In between new game frames the compositor keeps showing the last released image. The quads use premultiplied alpha and come after the projection layer.

The pose comes from the same located views the eyes are drawn with: the eye midpoint, then yaw and pitch of the head's forward. `hudQuadPose` and `aimQuadPose` in `src/vr/bridge.cpp` do that maths and the host checks cover them, including a rolled head.

### Bow Crosshair

The game itself has no bow crosshair; the flat port draws one (#228) where arrows land, 1.2% of the height right of and below the centre, or at the centre for the Strongbow. The game's aim follows its camera, not your head, so a head-locked dot would be wrong as soon as you look around. I put it on its own small quad along the native camera's aim ray: the head origin's forward, which is where the native camera points in the eyes, turned by that landing offset through the native projection, and at the flat dot's angular size. It keeps world up. It sits at the HUD distance rather than on the world, because I don't have the aim depth without reading back eye depth, and at 1.5 m it's nearer than what it covers in the first-person bow view, so occlusion and disparity agree. The scripted runs didn't reach a bow, so this part has host checks but no device capture yet.

### Settings

Startup only for now, in the standard's key names: `NGB_VR_HUD_DISTANCE` (`hud_distance`, 0.5 to 10 m, default 1.5), `NGB_VR_HUD_SCALE` (`hud_scale`, 1.0 is about 40 degrees wide) and `NGB_VR_HUD_VISIBLE` (`hud_visible`). `NGB_VR_WORLD_SCALE` is unchanged. `NGB_VR_HUD_OFF_FILE` hides the layer while the file exists, for the on/off comparison.

### Evidence

Both scenes were frozen on one retained frame and captured at a fixed pose and FOV, with the layer on, off, on again, at identity and at yaw 30, then a live capture. Each capture writes the layer (`xr-<t>-hud.ppm` and `-hud-alpha.pgm`), its black and white passes, both eyes and the flat frame. `tools/vr/check_hud_layer.py <run>` repeats the measurements.

| Check | Chapter 1 | Dojo Phase 1 |
| --- | --- | --- |
| HUD draws on the layer, screen draws left unclassified | 7, 0 | 71, 0 |
| World eyes, layer on against off | 0 changed pixels in either eye | 0 changed pixels in either eye |
| Layer pixels transparent, partial, opaque | 98.90%, 0.20%, 0.90% | 94.48%, 3.99%, 1.53% |
| Identity world plus layer against the flat frame, HUD pixels | MAE 0.175/255 | MAE 1.677/255 |
| Same, every pixel | MAE 1.968/255 | MAE 1.892/255 |

The whole-picture difference is the 1728 to 720 resize of the identity eye; the difference image is dark over the HUD. The dojo HUD has more antialiased text and gradient bars, and I composite in display space for that number (linear light gives 4.6/255 there, since the game blended in display space). The flat frame and the recomposite sit side by side in `review/flat-vs-recomposite.png`; the bar, Karma, Combo, Kill and Time are all there with no black box. `review/hud-over-checker.png` shows the layer's alpha.

| Cost, 24-second windows, live poses | HUD on | HUD off | HUD on |
| --- | --- | --- | --- |
| Chapter 1 eye fps, missed | 72.005, 0 | 72.007, 0 | 72.007, 0 |
| Chapter 1 GPU, both eyes (and the HUD passes) | 6.499 ms | 6.308 ms | 6.478 ms |
| Dojo eye fps, missed | 72.005, 0 | 71.999, 0 | 72.009, 0 |
| Dojo GPU, both eyes (and the HUD passes) | 5.037 ms | 4.834 ms | 5.038 ms |

The layer costs about 0.2 ms GPU when it's redrawn, which is once per 60 Hz game frame. Round 5 measured 6.3 ms in the same Chapter 1 view. The game ran at 60 fps outside the capture readbacks.

The runs are local and not in the repo: `r7-chapter/` and `r7-dojo/`, each with `cap/`, `review/`, `sequence.txt`, `bench.txt` and the run log. `r7-chapter-card/` is an earlier run that stopped on the Chapter 1 card, a whole 2D screen on the layer with no world.

### Still Open

The bow crosshair needs a capture in first person with a bow. Fades over gameplay darken the world eyes but not the layer, because a veil drawn into the black/white passes would add coverage instead of dimming what's there; round 8's transitions need one shared fade for eyes, HUD and panels. Pieces before the last world draw that aren't a repeat (mist, spray) stay out of both, and they were placed for the native camera alone. World geometry nearer than 1.5 m can still overlap the HUD's edges. Menus, the pause screen and cutscenes are round 8; a 2D screen with no world already lands on this layer, and the Quick Menu's blurred background reads a target, so it's skipped. Round 6 hasn't started: each eye frame still redraws the newest 60 Hz game frame.

## Round 8: Menus, Movies, Cutscenes and Fades

Updated 2026-12-02.

The whole game from boot now has a picture in the headset. Each retained frame is latched as world, panel, movie or cinema when it's sealed, from the producer's own state as that frame was drawn and from what the frame holds. The XR host keeps presenting at the display rate with fresh poses whatever the game is doing; nothing is ever drawn locked to the face.

### What Decides the Scene

`CaptureQuick` records four bits on the title's thread with the frame's draws: a Sofdec movie preparing or playing (`ngb_movie_active`), a native, host or quick menu owning input (`ngb_vr_menu_active`), the event runner `sub_001DBEE0` running (`ngb_vr_event_running`), and the HUD routine's own play test (`MEM32(0xD6AF00) == 1 && MEM8(0xDB5A63) >= 0x28`, `ngb_vr_in_play`). At seal:

| Frame | Presented As |
| --- | --- |
| Movie bit | Movie: the game's picture on the cinema-sized screen |
| Menu bit, or the flat port's own menu flag | Panel |
| No main world camera, or an opaque full-screen picture after the last world draw (a chapter card, an item's screen) | Panel |
| Event runner and not play, with a world camera | Cinema |
| Otherwise | World |

The event runner alone isn't enough. It loops through stretches of ordinary play too: the first run put Chapter 1's opening walk, health bar and all, on the cinema. Adding the play test keeps play in the world and leaves the waterfall shot on the cinema. The camera record `camera_to_view` copies (`ngb_vr_camera_record`) is logged as well; it was record 0 in both, so it doesn't separate them. Every change is logged as `[xr-scene] shown A -> B` and each frame's inputs every 120 frames as `[xr-scene] frame=...`.

### How Each Scene Is Shown

Panel: the frame's canonical picture, kept at seal (720x480, exactly what the flat game shows, its blur, dimming and fades included), on an opaque quad. It's world-locked with a yaw-only anchor at head height, placed when the scene changes and again on recentre, 2.0 m out and 50 degrees wide at 16:9 (`NGB_VR_MENU_DISTANCE`). It's redrawn once per game frame. With no world behind it, the projection layer is an opaque black cell of the fade swapchain at the eyes' own poses, so no eye is rendered at all. A menu over a world (pause, the Quick Menu) keeps redrawing that world in stereo with fresh poses, with a 40/64 black dim quad 0.6 m behind the panel.

Movie: the same panel at the cinema's size, 3 m out and 3.6 m wide, so FMVs play at the game's own rate (each game frame's picture) and shape, black round them.

Cinema: in-engine cutscenes go on a stereo cinema 3 m out and 3.6 m wide by default, as my VR notes say. The reason that matters here: the game's cutscene cameras cut and pan every few seconds, and inside them those would be forced teleports and turns, and characters outside the cut camera aren't drawn. Each eye is the game's own camera and projection moved 32 mm to its side, shifted so whatever is 3 m from the camera sits on the screen (`makeCinemaEye`). The cutscene's 2D is drawn into the same picture at screen depth. The picture goes in the eye swapchains once per game frame and is submitted as its own projection layer over the black one; each view's pose is the screen's orientation at that eye's position and its FOV is the screen's corners from there (`screenLayerView`). `NGB_VR_CUTSCENES=immersive` keeps cutscenes in the world. Into the cinema at once, back to the world after 8 game frames without a cutscene.

### One Fade

Every change of scene goes to black at once, holds 0.25 s and comes up over 0.35 s (`NGB_VR_FADE_ON_TRANSITION=0` turns it off). The game's own fade over a world frame, an untextured one-colour source-over draw covering the screen after the last world draw, is now classified `shared-fade`: it's no longer drawn in the eyes, and its coverage (black or white) joins the transition fade. That one fade is a quad 1 m in front of the head, 6 m square, submitted last, so it darkens the eyes, the HUD, the panel and the cinema together. SteamVR here has no colour scale extension, so the quad shows one of 65 cells of a static 520x16 swapchain written once (black on top, white below, cell k covering k/64). Round 7's open item is closed: Chapter 1's fade-in from the cutscene showed `shared-fade` on draw 425 and darkened eyes and layer alike.

### Cut Policy

Nothing in the eye context carries history from one retained frame to the next. Every replay starts from cleared scene targets, and a consumer of unwritten scene history is skipped, so a camera cut can't blend or smear. Each frame is still marked `cut` when its main camera turns or moves more than a 60 Hz step allows (0.35 in any rotation element, 1.5 units), or when its scene changes, and the host counts them. Round 6's interpolation must never blend across that mark. Scene changes are covered by the black hold, so the extra frame a game draws from its old camera when it switches is never seen.

### Evidence

Two 262-second runs on a private test title went from boot through the boot movie, the title, the main menu, New Game, the prologue movie and its scrolling text, Chapter 1's opening cutscene and into play. Each capture writes both eye swapchains, the HUD and panel layers, the flat frame and `xr-<t>-layers.txt`, the exact layers submitted with their poses, sizes and FOVs. `tools/vr/composite_layers.py <cap>` ray-casts every eye pixel through those layers in submission order and writes `-seen-left/right.png` and a review sheet with the flat frame beside both eyes. Transitions are captured automatically at 0, 0.3 and 0.7 s (`NGB_VR_CAPTURE_TRANSITIONS=1`), plus every 6 s.

Run 2 (the sheets are local):

| Transition | First Frame | 0.3 s | 0.7 s |
| --- | --- | --- | --- |
| Boot screens to the boot movie, and back | Black | Fade 0.82 | Movie on its screen, then the title panel |
| Title to the prologue movie, and back | Black | Fade 0.82 | Panel |
| Prologue text to Chapter 1 | Black (the game's own fade, 1.0) | Black | Black |
| World to the cutscene cinema | Black | Fade 0.96 | Fade 0.44, the waterfall shot on the screen |
| Cinema back to play | Black | Fade 0.84 | Play in stereo, the HUD on its layer |

No transition shows a stale or half-faded picture. The flat game crossfades from the cutscene into play there; the headset is black through it. The world eyes in those captures look down at the desk the headset sits on, so the panel and cinema appear tilted in them, as they would if you tilted your head.

| Scene, run 2, 2-second windows without captures | Eye fps | Missed | GPU per submission |
| --- | --- | --- | --- |
| Panel (boot, title, menus, prologue text) | 71.98 (71.77..72.02), 31 windows | 0 | 0.24 ms, redrawn once per game frame |
| Movie | 71.99 (71.79..72.06), 32 windows | 0 | 0.23 ms |
| Cinema (4 s shot) | 71.39, 1 window | 1 | 7.17 ms for both cinema eyes, once per game frame |
| World, Chapter 1 play | 72.0 steady; one load stall at entry (0.38) | 14 at the load | 7.1..7.4 ms both eyes and HUD |

The panel and movie numbers include the copy of the flat frame. The capture runs kept a copy of every flat frame for the contact sheets, which adds a little to the world number against round 7's 6.5 ms. Run 1 measured the same: panel 71.93 fps with 0 missed, movie 71.95 with 2.

### Still Open

Pause, the Quick Menu, the save statue and the shop weren't reached: the scripted Start and D-pad presses at 205 and 220 s landed while the event runner was still inside the opening and opened nothing. They go through the same menu bit and panel path as the title's menus, and with a world behind them they keep the dimmed stereo world. The panel is always 16:9; the game's 4:3 mode would need its shape. The pointer, a VR Settings page and the frozen-preview settings view are later work. Two-pass cinema eyes at 1728x1728 cost what world eyes cost, once per game frame rather than per display frame.

## Round 9: OpenXR Controller Input

Updated 2026-12-02.

I added one `xbox_pad` OpenXR action set in `src/vr/openxr_input.cpp`. It attaches once, before the session begins. The Frame profile has 14 boolean actions, two triggers, two sticks, two grips and two haptic outputs. Active profile changes print the resolved input paths. The runtime doesn't enumerate haptic outputs as input sources; its saved action binding JSON is the evidence for those two paths.

| Frame Control | Xbox or VR Result |
| --- | --- |
| Right A / B / X / Y | A / B / X / Y |
| Left D-Pad Up / Down / Left / Right | Xbox D-Pad |
| Left Stick and Click | Xbox Left Stick and Click |
| Right Stick and Click | Xbox Right Stick and Click |
| Left / Right Trigger | Xbox Left / Right Trigger, 0..255 |
| Left / Right Bumper | Black / White, Matching the Flat Port |
| Right Menu | Start |
| Left View Tap | Back; B When a Menu Owns Input |
| Left View Held 1 s | Recentre Once, with No Back Pulse |
| Menu + View | Start Only, Regardless of Release Order |
| Left / Right Grip | Reserved, Included in the Neutral Gate |
| Xbox Low / High Rumble Motors | Both Controller Haptic Outputs |

### Ownership and Focus

The XR thread syncs and samples actions once for each display token. `controller.cpp` turns that snapshot into the original Xbox pad and publishes it under a mutex. `xbox_InputGetStateRaw` reads that pad before remapping; the normal game read applies the existing bindings once. Both use the same packet number. The game and settings threads don't call OpenXR. Xbox port 0 stays connected while the XR session owns input, including when it is unfocused.

When VR is enabled, the input runtime skips SDL controller initialization and hotplug polling. A physical SDL pad can't overwrite the XR snapshot. Losing focus clears the pad, View timing and queued rumble immediately. Focus gain needs a complete neutral sample: no buttons, triggers at most 0.1, and sticks/grips at most 0.2. Held controls can't reactivate until that gate passes. The normal pad read also clears a delayed remapper result while input is disarmed.

View uses the shared `sfvr_view` timing. A short release gives the game a 90 ms Back pulse, or B when the host pause page, native menu or quick menu owns input. Holding View for one second queues one recentre and consumes the tap. Menu cancels the pending View gesture and blocks it until both controls are released. The final remapped state also removes Back whenever Start is set, so the game's Start+Back reset can't leak through a custom binding.

Recentre composes a yaw and horizontal translation into a new LOCAL reference space. It maps the current head midpoint onto the renderer's original head anchor without changing height or the game's camera. The space changes at a display boundary; both eyes are located again with that same predicted time and submitted in the new space. A runtime reference-space-change event uses its stated change time. No retained draw or renderer camera code changed in this round.

The shared `sfvr_haptics` queue takes the stronger Xbox motor magnitude for both hands, in 40 ms pulses. Startup strength defaults to 0.6; `NGB_VR_HAPTICS=0` disables it. Recentre uses the shared system pulse. Only the XR thread calls `xrApplyHapticFeedback`; focus loss stops both outputs. Diagnostic action injection suppresses physical haptics.

`NGB_VR=OFF` compiles none of the new route. With the VR build's runtime `NGB_VR=0`, the existing SDL path remains available. The arcade hosts receive no-op hooks because they share the input objects but have no XR session. The complete flat AArch64 target built with 205 compile commands and no VR source. Preprocessed `ingame_menu.c` and `xinput_device.c` with VR off were byte-identical to `ececbb7` (1,307,667 and 1,117,384 bytes).

### Controller Evidence and Reproduction

The host input test has 101 assertions covering the map, axis signs, tap/hold timing, both chord release orders, focus rearming, the production raw/remapped pad reads, rumble queuing and recentre composition. The action test has 506 assertions against the production OpenXR sampler with an injected API table. It checks all 22 suggested paths, attach ordering, action types, inactive values, game pad delivery, haptic target/amplitude/duration, focus stops and the desk guard. Configure with SDL2 development headers and the OpenXR SDK include directory to include both input tests:

```sh
cmake -S tools/vr -B build/vr-host-checks \
  -DNGB_FRAME_OPENXR_INCLUDE_DIR=/path/to/OpenXR-SDK/include
cmake --build build/vr-host-checks
ctest --test-dir build/vr-host-checks --output-on-failure
```

For the device routing check, book the idle Frame and install a private title with private state. Point `NGB_GAME_DIR` at the installed game for read-only input. Copy `tools/vr/controller-input.txt` into that private state, then put these overrides in its one-shot `diag.env`:

```sh
export NGB_VR_DESK=1
export NGB_VR_INPUT_SCRIPT=/path/to/private-state/controller-input.txt
export NGB_FRAME_SECONDS=32
export NGB_AUDIO=0 SDL_AUDIODRIVER=dummy RECOMP_KEYBOARD=0
```

This diagnostic substitutes sampled action values after the real XR synchronization and physical-input guard. It goes through the production mapper, mailbox, Xbox API and normal remapper. It doesn't use `RECOMP_PAD_HOST` or SDL injection. Rows contain seconds, focus, hexadecimal button bits from `vr/controller.h`, two triggers and four stick axes. Injection requires the desk guard. Any focused physical control ends the run before scripted values are applied; follow the shared 20-minute retry rule if that happens. No diagnostic head pose is used.

The 32-second launch of `NGBFrameVR9` accepted all 22 suggestions and logged the Frame profile for both hands. The runtime bound all 20 input actions and stored both haptic output paths. All 37 script rows reached the actual game pad. Half/full triggers became 128/255; stick inputs -1, 1, 0.5, -0.5 became -32767, 32767, 16384, -16384. Focus loss delivered neutral, a held focus-gain sample stayed neutral, and a fresh press worked after release. Menu+View delivered Start alone. The session ended after 2100 XR frames with zero predicted-time gaps. The API tests establish haptic calls; this run deliberately produced no physical haptic feedback.

A separate 60-second run left the title idle until its attract demo supplied a world camera. View holds at 5..6.3 s and 45..46.3 s queued recentre. When the first native world frame established the head anchor, the XR host created the new LOCAL space and located both eyes again successfully. The session ended cleanly after 4094 frames. It recorded 26 prediction gaps around the transition into 3D; it isn't a steady performance sample. `device-recenter/logs/run.log` holds that evidence. To repeat it, use `NGB_FRAME_SECONDS=60` with five script rows at 0, 5, 6.3, 45 and 46.3 seconds: focus 1 throughout, button bits 800 only at 5 and 45, and all analog fields zero. Use live poses and the same desk guard.

The logs stay on my machine. `device-input/logs/run.log` contains the action and pad trace; `device-input/runtime-bindings.json` is Steam's saved binding file for test app 4117454775. `device-flat/logs/run.log` records a fresh private Steam launch entering the flat game without the desktop settings screen, reaching 60 fps. Steam had no connected Frame pair during that launch, so this does not establish physical flat-button delivery. The installed Steam client already routes Frame pairs through Steam Input, whose Gamepad template and virtual Xbox mapping cover the full pad. The installed flat title wasn't changed.

Recheck the saved production trace with:

```sh
python3 tools/vr/check_input_log.py /path/to/device-input/logs/run.log \
  --runtime-bindings /path/to/device-input/runtime-bindings.json
```

A pass requires all 37 samples, exact button/axis values, neutral focus loss, rearming, Menu priority and both haptic output bindings. `flag-off.txt` records the preprocessing comparison, and `flat-elf.json` records the flat ABI check. Both temporary Steam titles and their private state were removed; no installed game data or saves were modified.

## Renderer Hitches

Updated 2026-12-02.

The hitches after round 6 were the renderer thread running out of time. That one thread runs the game's batches and redraws both eyes and the HUD layer every display frame. In heavy Chapter 1 views the two together filled it, so the frame the guest had just recorded sat in the queue, the guest's next `FrameWait` blocked and the game dipped into the 40s. Nothing else showed up: no fence waits to speak of, no pipeline builds in Chapter 1, no idle gaps, and the renderer stayed on the big cores. The flat title doesn't hit this because it has no eyes to draw.

### Tracing

`NGB_VR_HITCH_TRACE=<path>` (test only) writes one line per event, `kind start_ns duration_ns a b`, on the monotonic clock:

| Kind | What | a, b |
| --- | --- | --- |
| `B` | a game batch on the renderer thread | commands, core |
| `X` | a display frame's whole service | |
| `E` | one target in it (eyes 0 and 1, HUD 2) | eye + 16 x core, tape commands |
| `I` | the renderer idle over 1 ms | |
| `S` | a present executed (start is the seal time) | duration is record to seal; a is vblank to record |
| `G` | the guest waiting on the renderer over 0.3 ms | batch id |
| `F`, `Q`, `P` | a fence wait, queue submit or pipeline build over 0.2 ms | site, eye context |
| `K` | a matching worker job | |
| `U`, `V` | renderer or guest thread usage, twice a second | start is the time; then user us, system us, voluntary and involuntary switches, core, kHz, thread id |

`tools/vr/hitch_trace.py <run dir>` reads `trace.txt` and attributes every frame sealed over 20 ms after it was recorded to what the renderer thread did between the two. The flat title writes `B`, `S` and `G` too with `NGB_VR=0`.

### What They Were

Chapter 1, the same walk-and-turn pad script as round 6 (interpolation on throughout), the 64 s of play before the stop. One run each, starting from a cool headset.

| Chapter 1, 64 s | VR before | VR after | Flat |
| --- | --- | --- | --- |
| Frames sealed over 20 ms late | 199 (187 a minute) | 39 (37 a minute) | 1 |
| Hitch episodes (runs of those) | 29 (27 a minute) | 7 (6.6 a minute) | 1 |
| Worst record to seal | 60.0 ms | 31.2 ms | 30.6 ms |
| Renderer thread: game batches | 249 ms a second | 306 ms a second | 195 ms a second |
| Renderer thread: display frames | 436 ms a second | 350 ms a second | none |
| Renderer thread busy during a hitch | 94% | 92% | |
| Guest waiting on the renderer | 43 ms a second | 6 ms a second | 0.2 ms a second |

Before, 198 of the 199 late frames spent most of their wait behind display frames and one behind a batch; their spans had a median of 34 ms, 22 of it eye replays and 9 game batches, with no fence, pipeline or idle time in them. Fence waits came to 4.4 ms a second and pipeline builds 0.2. The flat title's one late frame was a 30 ms batch with a 5.6 ms pipeline build in it. Batch time moves around between runs with how heavy the views are; the after run's batches were heavier and it still held 60.

A `perf` profile of the renderer thread during the walk put 70.6% of its time in the eye replays and 22.8% in the game's batches. Inside the replays, 13.5% went to `UploadReused` comparing vertex constants the fixed function shader never reads, 10.5% to copying vertices, indices and constants the left eye had already uploaded, 8.3% to the driver recording, 4.3% to clearing per-draw structures, 4% to copying the header map for each replay and 2.8% to reading the clock per lerped draw. With the fixes the same profile has the eye replays at 51.3%.

### What Changed

All of it is in the VR build only; the flat title's 205 compile commands and its preprocessed `backend.cpp`, `threaded.cpp`, `shaders.cpp`, `texture.cpp`, `hle.cpp`, `cutscene_skip.c` and `pc_menu.c` are byte-identical to `bccabad`.

- Both eyes of a display frame record into one ring epoch, so the right eye draws from the vertices and indices the left eye uploaded (`RetainedDraw::eye_ring`, `eye_voff`).
- Fixed function eye draws bind whatever vertex constants are already in the ring this epoch instead of comparing 3 KB per draw; only point sizes and programs read them, and those still upload.
- An eye draw's constants carry its own camera, so they go straight to the ring without the compare and the second copy.
- The HUD passes and the panel and fade targets skip the tape's other draws before restoring their bytes.
- The replay assigns the tape's headers over its own map's nodes rather than building a new map per eye.
- The lerps time themselves once per display frame, not twice per draw.

### Numbers

| Chapter 1 game fps per 15 s | 216-231 | 231-246 | 246-261 | 261-276 | Half-seconds under 59 |
| --- | --- | --- | --- | --- | --- |
| VR before | 56.77 | 59.40 | 59.70 | 59.97 | 14 of 120 |
| VR after | 60.07 | 59.97 | 59.97 | 60.03 | 1 of 120 |
| Flat | 60.00 | 60.00 | 60.00 | 60.00 | 0 of 120 |

Eyes held 72.00 fps with no missed frames before and after.

| Chapter 1 delay, world display frames | p10 | p25 | Median | p75 | p90 | Max | At or under 30 ms | Moving frames repeating a step |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Before | 23.9 | 25.6 | 26.3 | 33.2 | 53.3 | 82.4 | 70% | 3.1% of 1392 |
| After | 24.9 | 26.0 | 26.9 | 28.1 | 33.4 | 54.6 | 84% | 1.6% of 1128 |

The before run's delay median was lower than round 6's 55 ms; that run had fewer hitch episodes in its walk. What the fix changes is the tail: the p90 came down from 53 to 33 ms.

The dojo fight with `NGB_CHEATS=1000` (round 7's script, 42 s of combat): the game ran 60.00, 59.73 and 59.87 fps per 15 s, eyes 72 fps with 3 missed, and 6 frames sealed over 20 ms late. Those came from one stall: four eye pipelines built in one display frame (21 ms) the first time a fight effect reached the eyes, with `NGB_D3D_SYNC_COMPILE=1` as all these runs set. I didn't rerun the flat dojo.

### What's Left

The remaining Chapter 1 hitches are the same thing at a smaller size: in those spans the renderer thread is still 92% busy, eye replays (now about 4.9 ms a display frame) on top of the game's batches. The driver's command recording and the per-draw state work are the rest of the eye cost; cutting that further means drawing both eyes in one pass (multiview) or reusing recorded eye commands across display frames, which is a bigger renderer change. Heat matters too: a fourth run back to back reached 86.4 C on the GPU and was stopped by the run script, and before it stopped the fence waits had grown and the game was down to 55 fps.

### After the Opening Cutscene

Updated 2026-12-02.

The cinema round saw the same pad script take one of two paths through the opening, and on one of them play after the cutscene ran 44 to 52 fps. The path is picked by the Start press at 58 s, which lands in the New Game prologue movie (`ninja_gaiden.sfd`). Sometimes it ends the movie (it ended at game frame 2313 in the slow runs) and sometimes the movie plays out to frame 4225, which moves everything after it by about 31 s. I didn't find why the same press is taken one time and not the other. Two more Start presses at 62 and 64 s make the skip happen every time, and all three runs with them took the slow path.

The slow stretch is a place, not the path. Chapter 1 starts in its heaviest view: the native camera there sees 228k vertices against about 177k further on, and the hitch round's own trace shows the same count at that spot. On the fast path the script walks away within a second of the cutscene ending; on the slow one Ryu stands there for 20 s. It's the hitch round's problem again: the renderer thread runs out of time. Over the 30 s after the cutscene it was 93% busy in the late frames' spans, 362 ms a second in the game's batches and 536 in display frames (7.7 ms each, against 4.8 in steady Chapter 1 play). Fence waits were 3.5 ms a second, pipeline builds none, idle 1.2. Of the 1058 frames sealed over 20 ms late, 982 spent most of their wait behind display frames and 76 behind batches.

A `perf` profile of the renderer thread over that stretch put 54% in the eye and HUD replays and 36.5% in the game's batches. Some of the replay work was repeated for each of the three passes a display frame makes over the same retained frame (two eyes and the HUD):

- copying the whole header map in, 3.5%
- pinning every draw's textures
- the check that the replay didn't change the retained camera, which hashed every draw's camera after each pass
- reading the clock twice a lerped draw for the lerp timing stat, 2.7%

Now the replay map keeps the tape's headers between passes and each pass undoes its own header changes, so only a new tape is copied in. The textures are pinned once a slot, the camera check runs after a display frame's last pass, and the lerps are timed on one display frame in 16. It's all VR only: with `NGB_VR=OFF` the flat build's 205 compile commands and the preprocessed `backend.cpp`, `threaded.cpp`, `shaders.cpp`, `texture.cpp`, `hle.cpp`, `launcher.c`, `cutscene_skip.c` and `pc_menu.c` are byte-identical to `a352e8b`.

| 30 s after the cutscene, slow path | Before | After |
| --- | --- | --- |
| Display frame service, median | 7.68 ms | 6.97 ms |
| Left eye, right eye, HUD, median | 4.01, 2.35, 1.19 ms | 3.59, 2.17, 0.95 ms |
| Renderer thread: display frames | 536 ms a second | 476 ms a second |
| Renderer thread: game batches | 362 ms a second | 362 ms a second |
| Frames sealed over 20 ms late | 1058 (982 behind display frames) | 299 (279) |
| Renderer lateness, median and p90 | 21.9, 32.4 ms | 9.5, 23.2 ms |
| Guest waiting on the renderer | 343 ms a second | 110 ms a second |

Game fps per 5 s over those 30 s:

| Run | 0-5 | 5-10 | 10-15 | 15-20 | 20-25 | 25-30 | Half-seconds under 59 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Before, blending on | 56.4 | 53.9 | 54.8 | 53.4 | 59.8 | 59.6 | 41 of 60 |
| Before, blending on, with `perf` | 55.9 | 51.9 | 47.5 | 52.1 | 57.8 | 55.0 | 46 of 60 |
| Before, blending off (cinema round, `run-before3`) | 59.3 | 57.6 | 59.9 | 59.2 | 60.0 | 60.0 | 15 of 60 |
| Header map and clock only | 53.1 | 55.5 | 59.3 | 57.3 | 60.1 | 60.1 | 24 of 60 |
| After, blending on | 59.2 | 59.8 | 59.3 | 60.0 | 59.9 | 59.8 | 12 of 60 |

Eyes held 72.00 fps with one missed display frame in each run. The cutscene before it is unchanged: 0.5% of moving and 0.3% of turning cinema frames repeated a step after, 1.0% and 1.2% before, step spread 0.019 and 0.027.

The delay isn't back to normal there yet. Over the same 30 s, world display frames had a delay median of 57.7 ms and p90 64.9 before, 49.0 and 54.9 after; by 5 s windows after the change it read 53.7, 51.3, 48.3, 50.6, 47.7 and then 28.9 once Ryu walks off. The presentation clock keeps its lead while the renderer is still late now and then (p90 23 ms), and it takes several seconds to come back down. I didn't get a flat run or an after run with blending off on this path: the headset was booked for the rest of the time.

What's left is the eye replays' own size in that view. The biggest pieces in the profile are the left eye copying every vertex and index into the ring each display frame (6.6% of the thread), the driver's recording (about 8%) and zeroing the 2.8 KB of draw constants per draw (4%). The first goes away if the retained frame's vertices are captured straight into GPU memory that lives as long as the tape, so eyes bind them instead of copying; that changes how `RetainedDraw` captures and owns its buffers.

## First Headset Test Fixes

Updated 2026-12-02.

Three things turned up in the full build: D-pad Up didn't open the Quick Menu, cutscenes juddered, and some close-ups had far too much depth. Play itself is unchanged.

### Quick Menu On

The Quick Menu is the port's own D-pad carousel, and `quick_menu_scale = 0` turns it off. That's the flat default, and the VR title inherited it. The VR title now defaults to 100 (`src/launcher.c`, only under `NGB_VR`). Its settings files get `vr_defaults = 1`; a VR settings file without it that has `quick_menu_scale = 0` written in gets 100 once, because the flat default wrote that 0 into every file whether anyone chose it or not. A 0 saved after that is a choice and stays. `quick_menu_freeze` was already on by default and nothing else gates the menu in VR.

The real `NGBFrameVR` settings file has only three lines, none of them the Quick Menu, so it gets the new default directly. A private test title with a copy of it, launched through Steam with no settings override, logged `[QUICK] menu open category=1` when the scripted D-pad Up arrived in Chapter 1 play, paused the game, drew the cards on the panel (`quick menu cards on the panel`) over the dimmed world for 12 s, and closed on B. The evidence run captures two seconds after `[QUICK] menu open` appears in the log, rather than at a scheduled time: composited as each eye sees it, the panel shows the blurred game with the carousel's card and arrows, over the dimmed world (`contact-sheet.png`, last row; the headset sat on a desk, so the panel is off to one side and tilted).

### Cutscene Cadence

The cinema used to be drawn once per game frame from the newest retained frame and held in the swapchain in between. At 72 Hz that shows 60 Hz content with every sixth display frame repeated, and a 30 Hz stretch in a 2-2-1 pattern. Now the cinema goes through round 6's presentation clock like the world: it's drawn every display frame, from the shown camera part of the way between two retained frames, with the draws lerped as in play. A pair never blends across a cut: besides round 8's mark (camera turn over 0.35 or move over 1.5 units, or a scene change), each sealed frame carries a shot number that counts cuts, and a pair from two shots shows the newer frame as drawn. The cinema quad itself is placed once per scene and each eye's layer view is rebuilt from that frame's eye position every display frame, so the screen stays put; nothing there was adding judder.

Two runs went through the same opening cutscene with the same pad script: before with blending off and round 8's fixed stereo (`NGB_VR_INTERP_OFF_FILE`, `NGB_VR_CINEMA_ADAPT=0`), after with both on. A step under a tenth of the local mean counts as a repeat, as in round 6.

| Opening cutscene, 72 Hz | Before | After |
| --- | --- | --- |
| Cinema display frames | 1387 | 1394 |
| The same picture twice in a row | 243 of 1372 (17.7%) | 20 of 1372 (1.5%) |
| Moving: repeated steps, step spread (median CV) | 16.7% of 1116, 0.448 | 1.4% of 1092, 0.022 |
| Turning: repeated steps, step spread | 18.2% of 1032, 0.447 | 1.6% of 1032, 0.032 |

Before, a sample window reads 0.65, 0.74, 0.83, 0.92, 1.0, 1.09, 0, 1.18, ...: a held picture every sixth refresh. After, it reads 0.73, 0.79, 0.83, ... 1.26 with no zero. The after picks were 1303 blends, 8 at cuts, 34 waiting on matching and 49 with no newer frame yet; those last two are what's left of the repeats. An earlier after run with two cutscenes and 18 shots measured 1.0% and 0.018.

`NGB_VR_CAPTURE_SHOTS=1` captured both eyes 45 display frames into each shot. A close-up captured at fraction 0.315 between two frames shows Ryu's face, headband, sword and hands whole in both eyes, with no doubled edge or tear (`contact-sheet.png`, first row; the streaks are the game's own water). The wide waterfall shot captured at 0.674 is clean too.

Drawing the cinema eyes every display frame costs what world eyes cost, now per display frame rather than per game frame; round 8 measured 7.17 ms for both cinema eyes. `NGB_VR_INTERP_OFF_FILE` turns the blending off for the cinema too. The cadence log has three more columns: the shot, the half separation and the convergence. `cine_cadence.py` measures it from that log.

### Cinema Depth

The cinema's eyes are the game camera moved half the separation to each side, with the picture shifted so the convergence distance sits on the screen (`makeCinemaEye`). Round 8 fixed those at 32 mm and 3 m. Now they follow each shot's depth.

At seal, a cinema frame copies a 48 by 32 grid of single texels from the game's own depth target into a small host buffer, in the canonical submission. The cinema eyes are the same camera a few centimetres over, so it's the depth they draw. The buffer is read once that submission's fence has signalled, which is normally before the frame is first shown (the presentation delay is about 27 ms). The depths are linearised with the frame's own projection; nothing drawn (a cleared 1.0) counts as infinitely far. `cinemaDepthFrom` takes the 2nd percentile as the nearest content, the median of the middle of the picture as the subject and the 98th percentile as the furthest.

`cinemaStereoTarget` converges on the subject, but never further than the screen's 3 m, so wide shots keep round 8's look. Then it cuts the separation until the nearest content is at most 0.4 degrees in front of the screen and the furthest at most 1.0 degree behind it, measured at the viewer: the cinema is 3.6 m wide at 3 m, so a point at depth z sits at `atan(1.2 h f (1/C - 1/z))` with f the game's horizontal projection scale. The 1.0 degree is the usual comfort budget and stays under the 1.2 degrees where a 64 mm eye pair would start to diverge on a 3 m screen. The crossed budget is smaller because the cutscene's 2D is drawn at screen depth, and my rule is to keep the scene behind the screen or the 2D in front of the nearest content. Separation never goes over 32 mm.

`CinemaStereo` changes it per display frame. Within a shot it eases toward the target with a 0.4 s time constant, but the separation is cut at once if the depth it has now would break a limit (a dolly in). A new shot snaps to its own depth; until that shot's depth is read it's flat (no separation). I didn't count how often that happened. `NGB_VR_CINEMA_ADAPT=0` keeps round 8's fixed stereo and `NGB_VR_CINEMA_FIXED_FILE` does that while the file exists. `NGB_VR_CINEMA_SEPARATION` is now the maximum.

`[xr-cinema]` logs each shot and once a second: the depth, the separation, the convergence, and what the nearest, subject and furthest content measure in degrees now and with round 8's fixed stereo, from the same depth. From the run (negative is in front of the screen):

| Shot | Near, subject, far (units) | Round 8: near, far | Now: half separation, convergence | Now: near, far |
| --- | --- | --- | --- | --- |
| Wide, the cliff | 3.4, 13.9, 3532 | +0.10, +0.94 | 32 mm, 3 m | +0.10, +0.94 |
| Close-up | 0.77, 1.07, 6.7 | -3.79, +0.72 | 9.0 mm, 1.07 | -0.40, +0.87 |
| Same shot, later | 0.71, 3.0, 6.6 | -4.19, +0.71 | 4.1 mm, 1.66 | -0.40, +0.23 |
| Long lens | 19.7, 28.9, 32.1 | +4.39, +4.69 | 6.8 mm, 3 m | +0.94, +1.00 |
| Near rock, sky | 1.5, 11.3, 3570 | -0.92, +0.93 | 13.9 mm, 3 m | -0.40, +0.40 |

The long-lens shot was the worst one in round 8: the game's narrow field of view magnifies disparity, and at 4.7 degrees behind the screen your eyes would have to diverge.

The pictures agree. Both cinema eye images span the screen exactly, so a column is the same place on the screen in each; `disparity.py` matches patches along rows (normalised correlation of at least 0.85, no second peak within 0.05) and turns right minus left into degrees at the viewer. The same shots in the before and after runs:

| Shot, measured from the eye pictures | Matches | Before: nearest, furthest | After: nearest, furthest |
| --- | --- | --- | --- |
| Wide, the waterfall | 3223, 3202 | +0.40, +0.90 | +0.40, +0.89 |
| Close-up, Ryu | 593, 665 | -4.08, +0.72 | -0.40, +0.66 |
| Long lens, the fallen ninja | 1891, 1756 | +4.58, +4.69 | +0.97, +1.00 |
| Near rocks | 2892, 3006 | -0.94, +0.87 | -0.40, +0.38 |
| Mid shot | 3503, 3597 | +1.04, +1.73 | +0.59, +1.00 |

Nearest and furthest are the 2nd and 98th percentiles of the matches. After, nothing measures more than 0.40 degrees in front or 1.00 behind, as the limits say, and the wide shot is unchanged. The pairs are side by side in `contact-sheet.png`. `NGB_VR_CAPTURE_SHOTS=1` is test only.

### Play and Cost

Chapter 1 play in the same run, between the second cutscene and the Quick Menu and after it closed:

| Chapter 1 play | 437fb79 | Now |
| --- | --- | --- |
| Game fps | 59.97 to 60.07 per 15 s | 59.7 and 59.4 over the two windows |
| Eye fps | 72.00 | 71.99 to 72.0 |
| Delay median, p90 | 26.9, 33.4 ms | 27.4, 39.9 ms and 26.9, 39.0 ms |

The run missed 36 display frames in all: 4 at the load into Chapter 1, 3 around the second cutscene and 29 around the two capture readbacks at the end. The depth read happens only for cinema frames. The play windows here are shorter than the hitch round's 15 s windows and come from one run, so the p90 difference isn't separable from run to run variation yet.

The same pad script takes one of two paths through the opening. In one the cutscene starts near game frame 8860 and a second short cutscene follows; in the other it starts near 7015 with no second one. The run above and a run of the 437fb79 package itself (`run-base1`) took the first path and both held 60 game fps in play. The two runs after the change took the second. There the 20 s of play after the cutscene ran at 44 to 52 game fps with blending on (renderer lateness 25 to 33 ms median, the hitch round's pattern), and 53 to 62 with it off. Play doesn't go through any of the new code: the cinema blend, the depth read and the stereo fit only act on cinema frames. I don't have a 437fb79 run on the second path to show the dip is old, so it's open.

### Checks

The host checks cover the disparity formula against the cinema eyes, a close-up and a wide shot's targets and limits, snapping at a cut, easing within a shot and the immediate cut on a dolly in. They pass 3/3. With `NGB_VR=OFF` all 205 flat compile commands match `437fb79` and the preprocessed `launcher.c`, `backend.cpp`, `threaded.cpp`, `hle.cpp`, `shaders.cpp`, `texture.cpp`, `cutscene_skip.c` and `pc_menu.c` are byte-identical.

### Still Open

30 Hz stretches haven't been looked at separately; after, 20 of 1372 cinema display frames still repeated a picture.

## Later Rounds

Round 6 interpolates the world between retained frames at predicted display time; with the renderer hitches cut its delay stays near 26 ms in Chapter 1 play (p90 33 ms). Round 7 put the HUD on its own layer; the bow crosshair still needs a device capture. Round 8 latched menus, movies and cutscenes onto a world-locked panel and a stereo cinema with one shared fade; round 6 captured pause and the Quick Menu.

The game camera's angles and height are unchanged. World scale is still a startup override; a live setting remains later work. The reached waterfall and dojo effects are covered, but I haven't established coverage of other water and haze areas from this inventory alone.
