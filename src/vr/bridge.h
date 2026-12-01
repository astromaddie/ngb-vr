#pragma once

#include <array>
#include <cstdint>

namespace ngb::vr
{
    struct FrameTiming
    {
        int64_t predictedDisplayTimeNs = 0;
        int64_t predictedDisplayPeriodNs = 0;
        bool shouldRender = false;
        // Round 6: the monotonic clock when the wait returned (0 unknown).
        int64_t waitedMonotonicNs = 0;
    };

    struct Pose
    {
        // OpenXR axes: +X right, +Y up, -Z forward. Quaternion order: x, y, z, w.
        std::array<float, 4> orientation{0.0f, 0.0f, 0.0f, 1.0f};
        std::array<float, 3> positionMeters{0.0f, 0.0f, 0.0f};
    };

    struct Fov
    {
        float angleLeft = 0.0f;
        float angleRight = 0.0f;
        float angleUp = 0.0f;
        float angleDown = 0.0f;
    };

    struct View
    {
        Pose pose;
        Fov fov;
    };

    struct LocatedViews
    {
        std::array<View, 2> eyes{};
        uint32_t count = 2;
    };

    struct EyeMatrices
    {
        // Column-major matrices using Vulkan's clip-space depth range [0, 1].
        std::array<float, 16> view{};
        std::array<float, 16> projection{};
    };

    struct FrameContext
    {
        FrameTiming timing;
        LocatedViews views;
        std::array<EyeMatrices, 2> eyes{};
        bool diagnosticIdentity = false;
        bool diagnosticCapture = false;
        // Round 8: how the host shows this frame (0 world, 1 panel, 2 movie,
        // 3 cinema). The renderer draws the cinema's eyes from it.
        uint8_t presentation = 0;
    };

    struct NativeCamera {
        // The game's row-vector D3D matrices. Keep this exact pair with its draws.
        std::array<float, 16> view{}, projection{};
    };
    bool makeNativeEye(const NativeCamera &native, const Pose &origin, const View &eye,
                       float worldUnitsPerMeter, NativeCamera &out) noexcept;
    bool makeClipCorrection(const NativeCamera &native, const NativeCamera &eye,
                            std::array<float, 16> &out) noexcept;
    bool visibleSphere(const NativeCamera &camera, const std::array<float,4>& sphere) noexcept;

    // A quad facing back along a direction at a distance, kept upright: its
    // orientation is the direction's yaw then pitch, never a roll.
    bool uprightQuad(const std::array<float,3> &from, const std::array<float,3> &direction, float distanceMeters,
                     Pose &out) noexcept;
    // The HUD follows head yaw and pitch from the midpoint of the two eyes.
    bool hudQuadPose(const LocatedViews &views, float distanceMeters, Pose &out) noexcept;
    // The game's aim ray: the native camera's forward (the head origin) turned by
    // the landing offset, given as tangents right and down of the centre.
    bool aimQuadPose(const Pose &origin, float rightTan, float downTan, float distanceMeters, Pose &out) noexcept;

    // Round 8. A world-locked screen: yaw only, at head height, placed when it
    // opens and on recentre. Its +Z faces back at the viewer.
    bool yawAnchor(const LocatedViews &views, float distanceMeters, Pose &out) noexcept;
    // One eye's projection view of a flat screen (the cinema): the screen's
    // orientation at the eye's own position, and the screen's corners as its FOV.
    bool screenLayerView(const Pose &screen, float widthMeters, float heightMeters,
                         const std::array<float,3> &eye, View &out) noexcept;
    // One eye of the stereo cinema: the game's own camera and projection moved
    // half the separation along its right axis (eye 0 left), with the picture
    // shifted so whatever is the convergence distance away sits on the screen.
    bool makeCinemaEye(const NativeCamera &native, uint32_t eye, float halfSeparationUnits,
                       float convergenceUnits, NativeCamera &out) noexcept;

    // Round 6. Predicted-time presentation. The game's frames carry the
    // monotonic time of the vblank they were made in; each display frame shows
    // the game as it was a delay before its predicted display time.
    struct PresentClock
    {
        int64_t leadNs = 0;             // display time minus the monotonic clock at the wait, steadiest seen
        int64_t delayNs = 33'000'000;   // how far behind the display the game is sampled
        // Round 6: when each new frame first became available after its vblank,
        // plus its spacing from the one before, over the last 60 frames (a second).
        std::array<int64_t, 60> needs{};
        std::size_t needCount = 0, needAt = 0;
        int64_t lastNewestNs = 0, periodNs = 0;
        bool started = false;
        // The game time (monotonic ns) to show at this display frame.
        int64_t sample(const FrameTiming &timing) noexcept;
        // After each pick: where the newest retained frame stood. The delay
        // grows quickly when the newest frame came late, and shrinks slowly.
        void observe(int64_t sampleNs, int64_t newestNs) noexcept;
    };
    enum class PickReason : uint8_t { None, Blend, Newest, Oldest, Equal };
    struct PresentPick
    {
        int older = -1, newer = -1;   // indices into the stamps; older -1 for a single frame
        float fraction = 1;           // 0 the older frame, 1 the newer
        PickReason reason = PickReason::None;
    };
    // Stamps oldest first. Never extrapolates: past the newest it shows the
    // newest, before the oldest the oldest.
    PresentPick pickPresent(const int64_t *stampsNs, std::size_t count, int64_t sampleNs) noexcept;

    class XrInterface
    {
    public:
        virtual ~XrInterface() = default;
        virtual bool waitFrame(FrameTiming &timing) = 0;
        virtual bool beginFrame() = 0;
        virtual bool locateViews(int64_t displayTimeNs, LocatedViews &views) = 0;
        // Pass a context only when the renderer produced both eyes. Null ends an empty frame.
        virtual bool endFrame(const FrameContext *projection) = 0;
    };

    using RenderFrame = bool (*)(void *user, const FrameContext &frame);

    enum class FrameStatus
    {
        Presented,
        Empty,
        WaitFailed,
        BeginFailed,
        LocateFailed,
        InvalidFrame,
        EndFailed
    };

    struct FrameResult
    {
        FrameStatus status = FrameStatus::Empty;
        FrameContext context{};
        bool hasContext = false;
        bool submittedProjection = false;
    };

    int64_t predictDisplayTime(int64_t displayTimeNs, int64_t displayPeriodNs, uint32_t framesAhead) noexcept;
    float metersToWorld(float meters, float worldUnitsPerMeter) noexcept;
    bool makeEyeMatrices(const View &view, float worldUnitsPerMeter, float nearPlane, float farPlane,
                         EyeMatrices &matrices) noexcept;
    FrameResult runFrame(XrInterface &xr, RenderFrame render, void *user, float worldUnitsPerMeter = 1.0f,
                         float nearPlane = 0.05f, float farPlane = 1000.0f);
    // A waiter may hand off one timing token; begin, locate, draw and submit stay
    // on the renderer thread and use this exact token throughout.
    FrameResult runWaitedFrame(XrInterface &xr, const FrameTiming &timing, RenderFrame render, void *user,
                              float worldUnitsPerMeter = 1.0f, float nearPlane = 0.05f, float farPlane = 1000.0f);
}
