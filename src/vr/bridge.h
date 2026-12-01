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
