#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "gpu/state.h"
#ifdef NGB_VR
namespace ngb::vr { struct FrameContext; struct EyeTarget; struct NativeCamera; struct CinemaDepth; }
#endif

namespace gpu {

// D3DCLEAR flags as the XDK defines them
enum : uint32_t {
    kClearTarget = 0xF0,  // ARGB channels
    kClearZ = 0x01,
    kClearStencil = 0x02,
};

// What the renderer takes from the game besides the Direct3D state, as of the call it draws for: a render thread
// draws later, when the game has moved on. Taken on the title's thread (Backend::CapturePeek), handed back before
// the call is drawn (Backend::UsePeek); a backend that draws at once takes it itself.
struct Peek {
    uint32_t draw_node = 0;    // the map piece being drawn (g_draw_node), 0 if none
    int32_t chunk_slot = -1;   // its chunk slot, -1 if none (debugging views)
    uint8_t towers = 0;        // stream 0's vertex buffer in the drawbridge towers' chunk (the section pull)
    uint8_t stretched = 0;     // the game's 2D in its widescreen mode (ngb_2d_stretched)
    uint8_t screen = 0;        // ngb_2d_screen_flags: 1 a menu now, 2 the last frame's menu or a 2D screen
    float hud_shape = 1;       // ngb_hud_shape
};
// The quick menu as the frame is presented (src/quick_ui.c draws it on the CPU)
struct QuickPeek {
    int percent = 0;           // its size, 0 off
    int frozen = 0;            // the game paused behind it: its background effect
    std::vector<uint32_t> layer;   // NGB_QUICK_WIDTH x NGB_QUICK_HEIGHT, empty when it is closed
    bool fps = false;              // the frame counter shown (src/fps_text.c)
    std::vector<uint32_t> fps_px;  // its picture when it changed this frame (kFpsWidth x kFpsHeight), else empty
    bool fps_lettered = false;     // that picture has the text (not yet: the font not loaded)
    bool version = false;          // the port's version shown (the main menu up, src/fps_text.c)
    std::vector<uint32_t> version_px;   // its picture when it changed (kFpsWidth x kFpsHeight), else empty
    int version_w = 0, version_h = 0;   // the text's size in it
    uint8_t crosshair = 0;              // Bow Crosshair shown (src/camera.c ngb_bow_aiming): 1 a bow, 2 the Strongbow
    std::vector<uint32_t> crosshair_px; // its picture once made (kCrosshairSize square), else empty
#ifdef NGB_VR
    uint8_t vr_scene = 0;               // round 8, the producer's own state this frame: kVrScene* bits
    int8_t vr_camera = -1;              // which camera record the frame's view came from (camera_to_view)
#endif
};

#ifdef NGB_VR
// The backend owns the resolved resources and starting targets. The recorder owns
// the command tape. Neither half may be recycled while a replay is using it.
// Round 8: what the producer was showing when the frame was drawn.
enum : uint8_t { kVrSceneMovie = 1, kVrSceneMenu = 2, kVrSceneEvent = 4, kVrScenePlay = 8 };
// How a retained frame is presented in the headset, latched when it is sealed.
enum : uint8_t { kPresentWorld = 0, kPresentPanel = 1, kPresentMovie = 2, kPresentCinema = 3 };
struct RetainedFrame {
    virtual ~RetainedFrame() = default;
    bool check = false;
    uint8_t present_as = kPresentWorld, producer = 0;
    int8_t camera_record = -1;
    bool world = false;          // it has the main world camera
    bool cut = false;            // its main camera isn't a continuation of the frame before's
    uint32_t shot = 0;           // counts cuts: frames of one shot share it
    // The game's own full-screen fade over a world frame, shared by every layer:
    // black or white and its coverage (0 none). Not drawn in the eyes.
    float fade_alpha = 0;
    uint8_t fade_white = 0;
    // The HUD layer this frame feeds (classified at seal): its draw count, its
    // shape and the Bow Crosshair's aim, as tangents from the native projection.
    uint32_t hud_generation = 0, hud_draws = 0;
    float hud_aspect = 16.0f / 9.0f;
    uint8_t crosshair = 0;
    float aim_right_tan = 0, aim_down_tan = 0, crosshair_tan = 0;
    // Round 6: the main world camera its draws used (valid with world), for
    // presentation interpolation between two retained frames.
    std::array<float, 16> camera_view{}, camera_projection{};
};
struct VrBounds { std::array<float,4> sphere{}, parent{}; };
#endif

class Backend {
public:
    virtual ~Backend() = default;
#ifdef NGB_VR
    virtual std::unique_ptr<RetainedFrame> RetainBegin() { return {}; }
    virtual void RetainSeal(RetainedFrame&, const Surface&) {}
    virtual void RetainReplayBegin(RetainedFrame&) {}
    virtual void RetainReplayEnd() {}
    virtual void RetainDiscard(std::unique_ptr<RetainedFrame>) {}
    virtual void RetainEye(const ngb::vr::FrameContext*, const ngb::vr::EyeTarget*) {}
    virtual void RetainHudPass(int) {}   // 0 over black, 1 over white, -1 the eyes
    virtual bool RetainQueryActive() const { return false; }
    virtual uint32_t RetainQueryId() const { return 0; }
    virtual void RetainExtra(const State&, uint32_t, uint32_t, const uint8_t*, const VrBounds&) {}
    // Round 6. The camera the eyes are built from for draws of the replayed
    // frame's main camera (null: its own). Each draw keeps its own camera as
    // the source of its correction.
    virtual void RetainShowCamera(const ngb::vr::NativeCamera*) {}
    // Round 6. For the next replayed draw, vertex bytes standing in for the
    // guest buffer starting at base (a CPU-moved mesh part of the way).
    virtual void RetainVertices(const uint8_t*, const uint8_t*, size_t) {}
    // Round 6. After the frame's quick menu is in use: a panel's copy of the
    // frame gets the Quick Menu's cards, as the flat presenter draws them.
    virtual void RetainPanelQuick(RetainedFrame&) {}
    // The cinema's stereo (2026-12-02): a sealed cinema frame's depth, once the
    // small read of what the game drew there is back (false until then), and the
    // separation and convergence the cinema eyes use from now on.
    virtual bool RetainCinemaDepth(RetainedFrame&, ngb::vr::CinemaDepth&) { return false; }
    virtual void RetainCinemaStereo(float /*half*/, float /*convergence*/) {}
#endif
    // the game's side of a call (Peek) and of a frame (QuickPeek), on the title's thread; and given back before
    // the call is drawn -- from then on the backend takes nothing itself
    virtual void CapturePeek(const State&, Peek&) {}
    virtual void CaptureQuick(QuickPeek&) {}
    virtual void UsePeek(const Peek&) {}
    virtual void UseQuick(const QuickPeek&) {}
    // the title's back buffer size, the output window may differ
    virtual bool Init(uint32_t width, uint32_t height) = 0;
    // rects: count D3DRECTs (4 x int32), null for the whole viewport
    virtual void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z,
                       uint32_t stencil) = 0;
    // indices: the title's 16 bit indices, null for non indexed draws, then start is the first vertex
    virtual void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) = 0;
    // src_rects: count D3DRECTs, dst_points: count POINTs (2 x int32), either null
    virtual void Copy(const Surface& src, const Surface& dst, uint32_t count, const uint8_t* src_rects,
                      const uint8_t* dst_points) = 0;
    virtual void Present(const Surface& front) = 0;
    // the CPU is about to touch this resource's memory: write GPU results back first
    virtual void Sync(uint32_t data_va, uint32_t size) = 0;
    // a lock that does not wait for the GPU (NOOVERWRITE): a result a frame or two old is what the console gives too
    virtual void SyncLate(uint32_t data_va) = 0;
    // SyncLate in two for the render thread: DeliverLate (any thread) writes the newest finished copy to guest memory,
    // false when there is none recent; RecordLate (in order with the draws) starts a copy for a later lock
    virtual bool DeliverLate(uint32_t) { return false; }
    virtual void RecordLate(uint32_t) {}
    virtual void Flush() = 0;
    virtual void SetGamma(const uint8_t* ramp /*3 x 256*/) = 0;

    // the XDK's fences and busy checks against the render thread; a backend that draws at once is never behind
    virtual uint32_t Fence() { return ++fence_; }
    virtual bool FencePending(uint32_t) { return false; }
    virtual void WaitFence(uint32_t) {}
    virtual bool Busy(uint32_t /*resource*/) { return false; }
    virtual void WaitResource(uint32_t /*resource*/) {}
    // after Present, out of every lock (d3d.c, the Swap hook's host section over): a renderer drawing on a thread of
    // its own waits here for the frame before, giving the virtual CPU to the title's other threads meanwhile
    virtual void FrameWait() {}
    // the title's visibility tests: the draws between counted, the count written to the report slot
    // (guest address) once known, as the GPU would
    virtual void VisibilityBegin() {}
    virtual void VisibilityEnd(uint32_t /*report_va*/) {}
    // frame interpolation (threaded.cpp): the commands that follow draw a frame again, a picture between the last
    // frame and this one; nothing goes back to the title (visibility counts) and its picture is shown at once
    virtual void SetReplay(bool) {}
    virtual void ReplaySkipped() {}   // a frame drawn without its replay (its targets fall behind)
    virtual void ReplayShowAt(int64_t /*at_us*/) {}   // the next replay's picture shown then (0 at once)
    virtual void ReplayIndex(int) {}   // which of the frame's replays (1-3) the next is: each its own render targets
    virtual void Pictures(int) {}      // pictures a frame now (the game's and its replays')
    // while set, each frame's own picture is held after its present until ShowHeld (when to show it, the
    // presenter's microsecond clock; 0 at once)
    virtual void SetHold(bool) {}
    virtual void ShowHeld(int64_t /*at_us*/) {}
    // the held picture now and `again` more times, step_us apart: a frame without in-between pictures (a menu,
    // a cut) still shown at the display's rate, which on a variable-refresh display otherwise jumps (it flickers)
    virtual void ShowHeldRepeated(int /*again*/, int64_t /*step_us*/) { ShowHeld(0); }

private:
    uint32_t fence_ = 0;
};

std::unique_ptr<Backend> CreateBackend();
// Init failed only because the device it shares is not up yet: call again later
inline bool g_init_retry = false;
// the same backend driven from a thread of its own: calls return once recorded
std::unique_ptr<Backend> CreateThreadedBackend(std::unique_ptr<Backend> inner);
// Frame interpolation (Graphics > Frame Interpolation, NGB_INTERP): wanted or not, read by the recording at each
// frame's end (src/d3d/hle.cpp sets it at each Swap)
extern std::atomic<int> g_interp;   // 0 off, 1 Full Rate, 2 Half Rate, 3 2x

// perf diagnostic: the title's thread recording for the render thread, and waiting on it
inline std::atomic<uint64_t> g_perf_capture_ns{0}, g_perf_wait_ns{0}, g_perf_waits{0};
inline std::atomic<uint64_t> g_perf_wait_kind_ns[6];  // read-back, resource, fence, flush, copy, next frame
inline std::atomic<uint64_t> g_perf_sync_late{0}, g_perf_sync_block{0};  // read-backs the title waited for, by cause

// F3: save the next frame, every draw and target, under diag::CaptureDir
inline std::atomic<bool> g_capture{false};

}  // namespace gpu
