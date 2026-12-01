# Ninja Gaiden Black VR Architecture

2026-12-01

This document records the first two implemented VR rounds and the ownership review for rounds 2 and 3. The implemented rounds add a build boundary, a pure renderer bridge, host-driven checks and a standalone OpenXR/Vulkan probe. They do not make the game renderer stereo yet.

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
| Recorded work | `gpu::Recorded` stores ordered renderer operations and state; interpolation restores and replays batches. | Keep complete frame records and owned resource versions alive through both eye renders. |
| Cameras | The renderer has view, projection and world state; the fixed-function and programmable vertex paths consume camera data differently. | Feed both eye cameras through every path and preserve camera-dependent outputs. |
| Targets and effects | Shadow, refraction, haze, bloom, copies and temporal effects use renderer targets. | Inventory eye dependencies, shared work, feedback and history before replaying. |
| Visibility | The game builds its own culling data from its camera. | Widen visibility for head movement without changing simulation or unrelated AI tests. |
| HUD and menus | Native HUD, menus and screen-space passes are part of the existing presentation path. | Classify and compose each pass with explicit depth, anchoring and transition rules. |
| Timing | The game advances on its emulated 60 Hz vblank; interpolation already replays recent work. | Keep simulation at 60 Hz and schedule presentation against each predicted XR display time. |

The probe is the base for later renderer rounds, not evidence that the game has stereo shader coverage, widened guest visibility, retained resources, semantic HUD composition, or a measured Frame GPU budget.

## Rounds 2 and 3: Ownership Gate

On 2026-12-01 I traced the production replay path at `31afc5d`. I stopped at the agreed renderer-rewrite gate. The command tape is reusable, but its resources and the backend's active frame are not an owned snapshot. Extending its lifetime alone would let an eye replay read newer guest memory and alter the next canonical game frame. This is a source-level finding, not a measured stereo failure.

The decisive case is a visibility test spanning two canonical batches. `Recorded::Run` executes each batch and releases the PFIFO gate (`src/d3d/gpu/threaded.cpp:571`). That progress must continue while the guest prepares a frame, since the guest can wait for GPU progress before presenting. A display-rate replay may therefore arrive between `VisibilityBegin` and `VisibilityEnd`.

`VulkanBackend::SetReplay` only changes replay mode and synchronizes stale replay targets (`src/d3d/vk/backend.cpp:624`). Replay visibility commands return early, but they don't clear or save the canonical `vis_on_`. `Draw` still begins queries whenever `vis_on_` is true (`backend.cpp:4565`), and `VisResults` adds those results to the guest's test. Calling the current replay in that interval would count eye geometry in the canonical visibility result. Copying vertex buffers doesn't fix that boundary.

The other ownership gaps are:

| Boundary | Source Evidence | Required Change |
|---|---|---|
| Guest resources | `HeaderCopy` owns header words and optionally a borrowed host pointer. `ResourceHost` otherwise reads guest memory (`gpu/headers.h`). `KeepVertices` only covers selected stream-0 fixed-function meshes (`threaded.cpp:1079`). | Retain every consumed stream range and resource version at the original draw, including reuse within one frame. Keep UP data alive with its owning batch. |
| Textures and palettes | `BindTexture` reads `HostPtr(d.data)` and palette guest memory directly (`backend.cpp:2557`, `:2600`), bypassing header host copies. | Route reads through retained versions or retain resolved immutable GPU resources. A header-only adapter cannot cover these reads. |
| Target history | `SyncReplayTargets` copies the current canonical colour targets into a replay namespace (`backend.cpp:1743`). It doesn't retain frame-start colour/depth history. `BindTexture` can invalidate every replay namespace when guest memory is reused (`backend.cpp:2483`). | Own a target baseline for the retained frame, including required depth and feedback inputs. Reset each eye's working targets from that baseline for repeated display frames. Canonical writes and invalidation must not change it. |
| Backend frame state | `Replay` saves `State`, headers and `Peek` (`threaded.cpp:721`). `Present` also changes HUD histories, classification and guest-visible frame counters (`backend.cpp:5426` through `:5448`). | Separate canonical frame completion from eye submission and isolate the mutable state needed to suspend and resume a partial canonical frame. |
| GPU lifetime | `EndFrame` recycles command buffers, descriptor pools and upload-ring slots after fences (`backend.cpp:1527`). Image retirement uses the backend frame count. | Retained ownership must outlive both CPU replay and its last GPU consumer. Keep the existing fence-protected submission slots; don't retain their transient bindings as persistent packets. |

The smallest safe redesign stays inside the existing renderer. Keep `Cmd`, the ordered tape, assembly and shader generation. Add immutable consumed-resource versions and a retained target baseline, then introduce separate canonical and eye frame contexts for query state, render history and submission. One backend owner can service XR requests between canonical batches without holding renderer or queue locks across `xrWaitFrame`. A second backend instance would still need the same retained resource and target baseline contract; it doesn't make those inputs immutable.

Before stereo, the production replay needs an identity comparison while the guest reuses buffer and texture addresses, plus a query check that interrupts a canonical test between batches. Replaying one retained frame repeatedly must leave its starting targets unchanged. These gates are still open. There are no round-2/3 eye images, eye-rate measurements, missed-frame counts or GPU timings to report, and no flat/skip policy has been implemented. The round-1 probe numbers above describe only the probe.

### Native Camera Boundary

The fixed-function camera is recoverable. `SyncDeferred` copies the draw's view, projection and four world matrices from the guest D3D device (`src/d3d/hle.cpp:87`), and `StateRanges` records them with the draw. They use row-vector D3D order, `World * View * Projection`, with translation at matrix elements 12 through 14. This avoids reading a newer camera from guest memory when an eye frame starts.

The existing dominant-camera selection is useful but isn't an unconditional camera service. It votes among matched perspective fixed-function draws (`threaded.cpp:1765`); draw noting only runs when interpolation is active and the picture count isn't one (`:2049`). The first camera can be the shadow camera. A retained frame needs camera groups from all relevant draws, independently of interpolation matching.

Eye injection must update the fixed-function WVP path, all skinned world-view matrices, projection and view-space lights together (`backend.cpp:4353` through `:4400`). The shader preserves precise position arithmetic for EQUAL-depth passes. Each eye must use one located pose/FOV through matrix construction and submission, with its native camera captured alongside the draws. Alternating runtime FOV and moving-head checks belong at that boundary.

I reran the existing host checks with GCC 13.3.0 on 2026-12-01: CTest passed 1/1. Reproduce them with the `tools/vr` commands above. They check the bridge and matrix protocol, not retained rendering. This review changes documentation only, so the flat Frame source list and compile options are unchanged; I haven't regenerated a compile database for this review.

### Dependencies for Rounds 4 Through 8

Programmable shaders produce Xbox screen-space positions through a different path from fixed function. Their position and camera-dependent outputs still need round 4's treatment, including matching EQUAL-depth overlays. Target-history ownership is needed now even though full eye-dependent effect classification belongs to round 4.

Round 5 still needs guest visibility widening; replay cannot recover culled geometry. Round 6 must sample game-frame pairs at predicted display time while preserving the 60 Hz guest clock. The current interpolation scheduler returns one picture below 118 Hz, so it isn't a 72 Hz XR scheduler. Rounds 7 and 8 still need semantic HUD ownership and frame-latched cinema modes. Skipping screen-space draws alone doesn't isolate the backend's presentation histories.

## Later Rounds

The main open questions are whether every reached programmable shader can be transformed from the game's camera to an eye camera, which resources need snapshots at their consumption point, and how to widen game visibility without changing game logic. Later rounds also need to classify target graphs, shadows, water, haze, bloom and temporal history; extract or anchor HUD and menus; and preserve cuts, movies, fades and pauses.

The pure matrices need identity-eye and runtime image checks before they become the renderer's production camera path. A later timing round should compare the 60 Hz game tick with the runtime's 72/90 Hz display periods. Performance choices, including multiview and render scale, depend on measured stereo cost on the Frame. No refresh-rate request or mid-session swapchain recreation belongs in this probe.
