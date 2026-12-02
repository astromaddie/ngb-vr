#include "vr/bridge.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace
{
    int failures = 0;

    void check(bool passed, const char *name)
    {
        if (!passed)
        {
            std::fprintf(stderr, "FAIL: %s\n", name);
            ++failures;
        }
    }

    bool near(float actual, float expected, float tolerance = 1.0e-4f)
    {
        return std::fabs(actual - expected) <= tolerance;
    }

    std::array<float,4> quatMul(const std::array<float,4>& a, const std::array<float,4>& b)
    {
        return {a[3]*b[0]+a[0]*b[3]+a[1]*b[2]-a[2]*b[1], a[3]*b[1]-a[0]*b[2]+a[1]*b[3]+a[2]*b[0],
                a[3]*b[2]+a[0]*b[1]-a[1]*b[0]+a[2]*b[3], a[3]*b[3]-a[0]*b[0]-a[1]*b[1]-a[2]*b[2]};
    }
    std::array<float,3> rotated(const std::array<float,4>& q, const std::array<float,3>& v)
    {
        const auto r = quatMul(quatMul(q, {v[0], v[1], v[2], 0}), {-q[0], -q[1], -q[2], q[3]});
        return {r[0], r[1], r[2]};
    }

    // Round 6. A 60 Hz game shown at a 72 or 90 Hz display: the sampled game
    // time steps evenly, picks blend two frames, and nothing extrapolates.
    void checkPresentation(int64_t display_ns, const char *label)
    {
        using ngb::vr::PickReason;
        const int64_t game_ns = 16'683'333, lead = 31'000'000;
        ngb::vr::PresentClock clock;
        std::vector<int64_t> stamps, sealed;
        for (int k = 0; k < 2000; ++k) {
            stamps.push_back(1'000'000'000 + int64_t(k) * game_ns);
            // Each frame is ready 6 to 20 ms after its vblank, unevenly.
            sealed.push_back(stamps.back() + 6'000'000 + int64_t((k * 7919) % 14) * 1'000'000);
        }
        int blends = 0, others = 0, backwards = 0;
        double step_min = 1e30, step_max = 0, old_min = 1e30, old_max = 0;
        int64_t previous = 0, previous_old = 0;
        for (int f = 0; f < 1800; ++f) {
            const int64_t waited = 1'100'000'000 + int64_t(f) * display_ns + int64_t((f * 31) % 3) * 400'000;
            ngb::vr::FrameTiming timing;
            timing.predictedDisplayTimeNs = 1'100'000'000 + int64_t(f) * display_ns + lead;
            timing.predictedDisplayPeriodNs = display_ns;
            timing.waitedMonotonicNs = waited;
            // The renderer keeps the five newest sealed frames.
            std::vector<int64_t> kept;
            for (size_t k = 0; k < stamps.size(); ++k) if (sealed[k] <= waited) kept.push_back(stamps[k]);
            if (kept.size() > 5) kept.erase(kept.begin(), kept.end() - 5);
            const int64_t sample = clock.sample(timing);
            const auto pick = ngb::vr::pickPresent(kept.data(), kept.size(), sample);
            clock.observe(sample, kept.back());
            if (f < 300) { previous = sample; previous_old = kept.back(); continue; }
            if (pick.reason == PickReason::Blend) ++blends; else ++others;
            const double shown = pick.reason == PickReason::Blend ?
                double(kept[size_t(pick.older)]) + pick.fraction * double(kept[size_t(pick.newer)] - kept[size_t(pick.older)]) :
                double(kept[size_t(pick.newer)]);
            const double step = double(sample - previous), old_step = double(kept.back() - previous_old);
            backwards += shown < double(previous) - 1;
            step_min = std::min(step_min, step); step_max = std::max(step_max, step);
            old_min = std::min(old_min, old_step); old_max = std::max(old_max, old_step);
            previous = sample;
            previous_old = kept.back();
        }
        char name[160];
        std::snprintf(name, sizeof name, "%s: at least 99%% of settled display frames blend two game frames (%d of %d)", label, blends, blends + others);
        check(others * 100 <= blends + others, name);   // (the 95th percentile delay lets a rare late frame repeat)
        std::snprintf(name, sizeof name, "%s: the shown game time steps evenly (%.3f..%.3f ms)", label, step_min / 1e6, step_max / 1e6);
        check(step_min > display_ns - 1'100'000 && step_max < display_ns + 1'100'000, name);
        std::snprintf(name, sizeof name, "%s: newest-frame presentation repeats frames (%.3f..%.3f ms)", label, old_min / 1e6, old_max / 1e6);
        check(old_min == 0 && old_max >= game_ns, name);
        check(backwards == 0, "the shown game time never goes back");
        check(clock.delayNs > 20'000'000 && clock.delayNs < 45'000'000, "the delay settles near the newest frame's lateness");

        const int64_t three[] = {100, 200, 300};
        auto pick = ngb::vr::pickPresent(three, 3, 250);
        check(pick.reason == PickReason::Blend && pick.older == 1 && pick.newer == 2 && near(pick.fraction, 0.5f), "a sample between two frames blends them");
        pick = ngb::vr::pickPresent(three, 3, 400);
        check(pick.reason == PickReason::Newest && pick.newer == 2 && pick.older < 0 && pick.fraction == 1, "past the newest frame shows it, never extrapolates");
        pick = ngb::vr::pickPresent(three, 3, 50);
        check(pick.reason == PickReason::Oldest && pick.newer == 0 && pick.older < 0, "before the oldest frame shows it");
        const int64_t same[] = {100, 200, 200, 300};
        pick = ngb::vr::pickPresent(same, 4, 200);
        check(pick.reason == PickReason::Blend && pick.newer == 3 && pick.fraction == 0, "a stamp shared by two frames picks the later span");
        const int64_t flat[] = {100, 100};
        pick = ngb::vr::pickPresent(flat, 2, 100);
        check(pick.reason == PickReason::Newest && pick.newer == 1, "two frames of one vblank show the newer");
        check(ngb::vr::pickPresent(nullptr, 0, 0).reason == PickReason::None, "no frames, no pick");
    }

    void checkHudPlacement()
    {
        auto axis = [](float x, float y, float z, float degrees) {
            const float h = degrees * 0.00872664626f;
            return std::array<float,4>{x*std::sin(h), y*std::sin(h), z*std::sin(h), std::cos(h)};
        };
        // Yaw 40, pitch 10, then a 30 degree head roll.
        const auto head = quatMul(quatMul(axis(0,1,0,40), axis(1,0,0,10)), axis(0,0,1,30));
        ngb::vr::LocatedViews views{};
        views.eyes[0].pose.orientation = views.eyes[1].pose.orientation = head;
        views.eyes[0].pose.positionMeters = {0.968f, 1.6f, -0.5f};
        views.eyes[1].pose.positionMeters = {1.032f, 1.6f, -0.5f};
        ngb::vr::Pose quad;
        check(ngb::vr::hudQuadPose(views, 1.5f, quad), "the HUD quad has a pose");
        const auto right = rotated(quad.orientation, {1, 0, 0});
        const auto forward = rotated(quad.orientation, {0, 0, -1});
        const auto headForward = rotated(head, {0, 0, -1});
        check(near(right[1], 0.0f), "the HUD never rolls with the head");
        check(near(forward[0], headForward[0]) && near(forward[1], headForward[1]) && near(forward[2], headForward[2]),
              "the HUD follows head yaw and pitch");
        const float dx = quad.positionMeters[0] - 1.0f, dy = quad.positionMeters[1] - 1.6f, dz = quad.positionMeters[2] + 0.5f;
        check(near(std::sqrt(dx*dx + dy*dy + dz*dz), 1.5f), "the HUD sits at its distance from the eye midpoint");
        check(near(dx, 1.5f*headForward[0]) && near(dz, 1.5f*headForward[2]), "the HUD is centred on the view");

        ngb::vr::Pose origin;
        origin.orientation = axis(0,1,0,-20);
        origin.positionMeters = {0.1f, 1.5f, 0.2f};
        ngb::vr::Pose aim;
        check(ngb::vr::aimQuadPose(origin, 0.0f, 0.0f, 2.0f, aim), "the aim quad has a pose");
        const auto originForward = rotated(origin.orientation, {0, 0, -1});
        check(near(aim.positionMeters[0], 0.1f + 2*originForward[0]) && near(aim.positionMeters[2], 0.2f + 2*originForward[2]),
              "a straight bow aims along the native camera's forward");
        check(ngb::vr::aimQuadPose(origin, 0.05f, 0.05f, 2.0f, aim), "an offset aim has a pose");
        const auto local = rotated({-origin.orientation[0], -origin.orientation[1], -origin.orientation[2], origin.orientation[3]},
            {aim.positionMeters[0]-0.1f, aim.positionMeters[1]-1.5f, aim.positionMeters[2]-0.2f});
        check(local[0] > 0 && local[1] < 0 && near(local[0], -local[2]*0.05f) && near(local[1], local[2]*0.05f),
              "a bow's landing offset is right of and below the native centre");
        check(near(rotated(aim.orientation, {1, 0, 0})[1], 0.0f), "the crosshair keeps world up");
        check(!ngb::vr::aimQuadPose(origin, NAN, 0.0f, 2.0f, aim), "an invalid aim is refused");
    }

    struct FakeXr final : ngb::vr::XrInterface
    {
        ngb::vr::FrameTiming nextTiming{1'000'000'000, 11'111'111, true};
        ngb::vr::LocatedViews nextViews{};
        std::vector<std::string> calls;
        int64_t locatedAt = 0;
        bool waitOk = true;
        bool beginOk = true;
        bool locateOk = true;
        bool endOk = true;
        bool sawProjection = false;
        int64_t endedAt = 0;
        float submittedLeftXOffset = 0.0f;
        std::array<float, 2> submittedEyeX{};
        std::array<float, 2> submittedEyeProjectionX{};

        FakeXr()
        {
            nextViews.eyes[0].fov = {-0.9f, 0.8f, 0.7f, -0.75f};
            nextViews.eyes[1].fov = {-0.8f, 0.9f, 0.72f, -0.7f};
            nextViews.eyes[0].pose.positionMeters[0] = -0.032f;
            nextViews.eyes[1].pose.positionMeters[0] = 0.032f;
        }

        bool waitFrame(ngb::vr::FrameTiming &timing) override
        {
            calls.emplace_back("wait");
            timing = nextTiming;
            return waitOk;
        }
        bool beginFrame() override
        {
            calls.emplace_back("begin");
            return beginOk;
        }
        bool locateViews(int64_t displayTimeNs, ngb::vr::LocatedViews &views) override
        {
            calls.emplace_back("locate");
            locatedAt = displayTimeNs;
            views = nextViews;
            return locateOk;
        }
        bool endFrame(const ngb::vr::FrameContext *projection) override
        {
            calls.emplace_back("end");
            sawProjection = projection != nullptr;
            if (projection)
            {
                endedAt = projection->timing.predictedDisplayTimeNs;
                for (std::size_t i = 0; i < projection->eyes.size(); ++i)
                {
                    submittedEyeX[i] = projection->eyes[i].view[12];
                    submittedEyeProjectionX[i] = projection->eyes[i].projection[8];
                }
                submittedLeftXOffset = submittedEyeProjectionX[0];
            }
            return endOk;
        }
    };

    bool renderCount(void *user, const ngb::vr::FrameContext &frame)
    {
        int *count = static_cast<int *>(user);
        ++*count;
        return frame.timing.shouldRender && frame.views.count == 2;
    }

    void checkTiming()
    {
        using ngb::vr::predictDisplayTime;
        check(predictDisplayTime(2'000'000'000, 13'888'889, 1) == 2'013'888'889, "72 Hz prediction advances one period");
        check(predictDisplayTime(2'000'000'000, 11'111'111, 3) == 2'033'333'333, "90 Hz prediction advances three periods");
        check(predictDisplayTime(37, 0, 5) == 37, "zero period leaves the predicted time unchanged");
        check(predictDisplayTime(37, -1, 2) == 37, "negative period leaves the predicted time unchanged");
        check(predictDisplayTime(37, 10, 0) == 37, "zero frame lead leaves the predicted time unchanged");
        check(predictDisplayTime(std::numeric_limits<int64_t>::max() - 2, 10, 1) ==
                  std::numeric_limits<int64_t>::max(),
              "display time prediction saturates on overflow");
    }

    void checkMatrices()
    {
        ngb::vr::View view{};
        view.fov = {-0.6f, 0.8f, 0.7f, -0.4f};
        view.pose.positionMeters = {0.25f, -0.5f, 1.0f};
        ngb::vr::EyeMatrices matrices{};
        check(ngb::vr::makeEyeMatrices(view, 4.0f, 0.1f, 100.0f, matrices), "valid eye produces matrices");
        check(near(matrices.view[12], -1.0f) && near(matrices.view[13], 2.0f) && near(matrices.view[14], -4.0f),
              "eye translation uses world units per meter");

        const float left = std::tan(view.fov.angleLeft);
        const float right = std::tan(view.fov.angleRight);
        const float up = std::tan(view.fov.angleUp);
        const float down = std::tan(view.fov.angleDown);
        check(near(matrices.projection[0], 2.0f / (right - left)), "asymmetric horizontal FOV sets projection scale");
        check(near(matrices.projection[8], (right + left) / (right - left)), "asymmetric horizontal FOV keeps its center offset");
        check(near(matrices.projection[5], -2.0f / (up - down)), "Vulkan projection flips the vertical axis");
        check(near(matrices.projection[9], -(up + down) / (up - down)), "asymmetric vertical FOV keeps its center offset");
        check(near(matrices.projection[10], -100.0f / 99.9f), "Vulkan projection uses zero-to-one depth");
        check(near(matrices.projection[14], -10.0f / 99.9f), "near and far planes map into Vulkan depth");

        view.pose.orientation = {0.0f, std::sqrt(0.5f), 0.0f, std::sqrt(0.5f)};
        view.pose.positionMeters = {0.0f, 0.0f, 0.0f};
        check(ngb::vr::makeEyeMatrices(view, 1.0f, 0.1f, 100.0f, matrices), "rotated eye produces a view matrix");
        // A +90 degree Y pose makes the inverse view rotate the world by -90 degrees.
        check(near(matrices.view[2], 1.0f) && near(matrices.view[8], -1.0f), "view matrix inverts eye rotation");

        view.pose.orientation = {0.0f, 0.0f, 0.0f, 0.0f};
        check(!ngb::vr::makeEyeMatrices(view, 1.0f, 0.1f, 100.0f, matrices), "zero quaternion is rejected");
        view.pose.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
        view.fov.angleRight = view.fov.angleLeft;
        check(!ngb::vr::makeEyeMatrices(view, 1.0f, 0.1f, 100.0f, matrices), "collapsed FOV is rejected");
        check(near(ngb::vr::metersToWorld(1.25f, 80.0f), 100.0f), "world scale converts meters into game units");
        view.fov = {-0.6f, 0.8f, 0.7f, -0.4f};
        view.pose.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
        view.pose.positionMeters = {std::numeric_limits<float>::max(), 0.0f, 0.0f};
        check(!ngb::vr::makeEyeMatrices(view, 2.0f, 0.1f, 100.0f, matrices),
              "overflowed eye translation is rejected");
    }

    void checkNativeCamera()
    {
        using namespace ngb::vr;
        auto point = [](const std::array<float, 16>& m, std::array<float, 4> p) {
            std::array<float, 4> q{};
            for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) q[c] += p[r] * m[r * 4 + c];
            return q;
        };
        for (float h : {-1.0f, 1.0f}) {
            NativeCamera native{}, out;
            native.view[0] = native.view[5] = native.view[10] = native.view[15] = 1;
            native.projection[0] = native.projection[5] = 1;
            native.projection[10] = h * 9 / 8;
            native.projection[11] = h;
            native.projection[14] = -9.0f / 8;
            View eye;
            eye.fov = {std::atan(-0.5f), std::atan(1.0f), std::atan(0.75f), std::atan(-0.25f)};
            check(makeNativeEye(native, {}, eye, 4, out), "native perspective produces an eye");
            auto low = point(out.projection, {-1, -0.5f, h * 2, 1});
            auto high = point(out.projection, {2, 1.5f, h * 2, 1});
            check(near(low[0] / low[3], -1) && near(low[1] / low[3], -1) &&
                  near(high[0] / high[3], 1) && near(high[1] / high[3], 1), "native eye preserves asymmetric FOV bounds and vertical sign");
            auto n = point(out.projection, {0, 0, h, 1});
            auto f = point(out.projection, {0, 0, h * 9, 1});
            check(near(n[2] / n[3], 0) && near(f[2] / f[3], 1), "native near and far depth remain unchanged");
            Pose origin;
            origin.orientation = {0, std::sqrt(0.5f), 0, std::sqrt(0.5f)};
            origin.positionMeters = {3, -2, 7};
            eye.pose = origin;
            eye.pose.positionMeters[2] -= 0.25f;
            check(makeNativeEye(native, origin, eye, 4, out) && near(out.view[12], -1) &&
                  near(out.view[13], 0) && near(out.view[14], 0), "rotated head origin keeps eye translation in camera axes");
            eye.pose = {};
            eye.pose.positionMeters[0] = 0.032f;
            makeNativeEye(native, {}, eye, 100, out);
            auto nearPoint = point(out.projection, point(out.view, {0, 0, h * 100, 1}));
            auto farPoint = point(out.projection, point(out.view, {0, 0, h * 1000, 1}));
            const float center = -h * out.projection[8];
            check(nearPoint[0] / nearPoint[3] < farPoint[0] / farPoint[3] &&
                  farPoint[0] / farPoint[3] < center, "right eye shifts near geometry farther left than distant geometry");
            native.projection[11] = 0;
            check(!makeNativeEye(native, {}, eye, 100, out), "non-perspective camera is rejected");
        }
    }

    void checkWaitedFrame()
    {
        using namespace ngb::vr;
        FakeXr xr;
        FrameTiming handed{2'000'000'000, 13'888'889, true};
        int renders = 0;
        auto result = runWaitedFrame(xr, handed, renderCount, &renders);
        check(result.submittedProjection && renders == 1 && xr.locatedAt == handed.predictedDisplayTimeNs &&
              xr.endedAt == handed.predictedDisplayTimeNs && xr.calls == std::vector<std::string>{"begin", "locate", "end"},
              "waiter token is consumed once without another wait");
        FakeXr invalid;
        result = runWaitedFrame(invalid, {}, renderCount, &renders);
        check(result.status == FrameStatus::InvalidFrame && invalid.calls == std::vector<std::string>{"begin", "end"},
              "invalid waiter token ends empty without locating at zero");
        FakeXr rejected;
        rejected.endOk = false;
        result = runWaitedFrame(rejected, handed, renderCount, &renders);
        check(result.status == FrameStatus::EndFailed && !result.submittedProjection, "failed submission is never counted as a projection");
    }

    void checkVisibility()
    {
        using namespace ngb::vr;
        NativeCamera camera;
        camera.view[0]=camera.view[5]=camera.view[10]=camera.view[15]=1;
        camera.projection[0]=camera.projection[5]=1;
        camera.projection[10]=10.f/9; camera.projection[11]=1; camera.projection[14]=-10.f/9;
        check(visibleSphere(camera,{0,0,5,0.1f}),"sphere inside native frustum");
        check(!visibleSphere(camera,{0,0,-5,0.1f}),"sphere behind eye is rejected");
        check(!visibleSphere(camera,{6,0,5,0.1f}),"sphere outside side plane is rejected");
        check(visibleSphere(camera,{5,0,5,0.1f}),"sphere crossing side plane is kept");
        check(!visibleSphere(camera,{0,0,12,0.1f}),"sphere beyond far plane is rejected");
        check(visibleSphere(camera,{0,0,-5,-1}),"negative-radius native marker stays uncullable");
        View eye; eye.fov={-.7f,.7f,.7f,-.7f};
        NativeCamera a,b;
        for (int i=0;i<120;++i) {
            eye.fov.angleRight=.7f+(i&1 ? .000174532925f : -.000174532925f);
            check(makeNativeEye(camera,{},eye,1,a),"alternating FOV produces a visibility camera");
            const bool actual=visibleSphere(a,{0,0,5,.1f});
            check(actual,"alternating FOV keeps interior sphere visible");
            check(makeNativeEye(camera,{},eye,1,b) && a.view==b.view && a.projection==b.projection,
                  "visibility and draw use the same FOV snapshot");
        }
    }

    void checkInjectedFrameLoop()
    {
        FakeXr xr;
        int renders = 0;
        const ngb::vr::FrameResult result = ngb::vr::runFrame(xr, renderCount, &renders, 100.0f);
        check(result.status == ngb::vr::FrameStatus::Presented && result.submittedProjection, "injected XR frame submits both rendered eyes");
        check(xr.calls == std::vector<std::string>{"wait", "begin", "locate", "end"}, "frame protocol waits, begins, locates and ends in order");
        check(renders == 1, "renderer callback runs once for a stereo frame");
        check(xr.locatedAt == xr.nextTiming.predictedDisplayTimeNs && xr.endedAt == xr.locatedAt,
              "locate and projection submission use the same predicted display time");
        check(xr.sawProjection && !near(xr.submittedLeftXOffset, 0.0f) &&
                  !near(xr.submittedEyeProjectionX[1], xr.submittedLeftXOffset),
              "each eye keeps its asymmetric projection offset");
        check(near(xr.submittedEyeX[0], 3.2f) && near(xr.submittedEyeX[1], -3.2f),
              "each eye gets its own scaled inverse pose");

        FakeXr standby;
        standby.nextTiming.shouldRender = false;
        renders = 0;
        const ngb::vr::FrameResult empty = ngb::vr::runFrame(standby, renderCount, &renders);
        check(empty.status == ngb::vr::FrameStatus::Empty && !empty.submittedProjection && !standby.sawProjection,
              "standby frame ends without a projection layer");
        check(renders == 0 && standby.calls.size() == 4, "standby still polls and ends the XR frame");

        FakeXr failed;
        failed.locateOk = false;
        const ngb::vr::FrameResult locateFailure = ngb::vr::runFrame(failed, renderCount, &renders);
        check(locateFailure.status == ngb::vr::FrameStatus::LocateFailed && failed.calls.back() == "end" && !failed.sawProjection,
              "failed view location still ends an empty XR frame");
    }
}

namespace
{
    // Round 8: the world-locked screen, its layer views and the stereo cinema.
    void checkCinema()
    {
        auto axis = [](float x, float y, float z, float degrees) {
            const float h = degrees * 0.00872664626f;
            return std::array<float,4>{x*std::sin(h), y*std::sin(h), z*std::sin(h), std::cos(h)};
        };
        ngb::vr::LocatedViews views{};
        const auto head = quatMul(quatMul(axis(0,1,0,30), axis(1,0,0,-25)), axis(0,0,1,20));
        views.eyes[0].pose.orientation = views.eyes[1].pose.orientation = head;
        views.eyes[0].pose.positionMeters = {-0.032f, 1.5f, 0.0f};
        views.eyes[1].pose.positionMeters = {0.032f, 1.5f, 0.0f};
        ngb::vr::Pose screen;
        check(ngb::vr::yawAnchor(views, 3.0f, screen), "the cinema anchor has a pose");
        check(near(screen.positionMeters[1], 1.5f), "the cinema sits at head height whatever the head's pitch");
        check(near(rotated(screen.orientation, {1, 0, 0})[1], 0.0f) && near(rotated(screen.orientation, {0, 0, 1})[1], 0.0f),
              "the cinema is upright, with no pitch or roll");
        const float dx = screen.positionMeters[0], dz = screen.positionMeters[2];
        check(near(std::sqrt(dx*dx + dz*dz), 3.0f) && near(std::atan2(-dx, -dz), 30.0f * 0.01745329252f, 1e-3f),
              "the cinema is 3 m out along the head's yaw");
        // The layer views from a screen straight ahead of eyes 64 mm apart.
        views.eyes[0].pose.orientation = views.eyes[1].pose.orientation = quatMul(axis(1,0,0,-25), axis(0,0,1,20));
        check(ngb::vr::yawAnchor(views, 3.0f, screen), "a straight-ahead cinema has a pose");
        ngb::vr::View left, right;
        check(ngb::vr::screenLayerView(screen, 3.6f, 2.025f, views.eyes[0].pose.positionMeters, left) &&
              ngb::vr::screenLayerView(screen, 3.6f, 2.025f, views.eyes[1].pose.positionMeters, right), "both eyes see the screen");
        // Each FOV edge lands on the screen's edge: a ray through the left edge
        // at the eye's own position hits x = -1.8 m in the screen's frame.
        const float half = std::atan(1.8f / 3.0f);
        check(near(left.fov.angleRight - left.fov.angleLeft, right.fov.angleRight - right.fov.angleLeft, 1e-3f) &&
              near(left.fov.angleRight + left.fov.angleLeft, std::atan(1.832f/3.0f) - std::atan(1.768f/3.0f), 1e-4f) &&
              left.fov.angleRight > half - 0.02f, "the screen spans about 62 degrees from 3 m");
        check(left.fov.angleRight > right.fov.angleRight && left.fov.angleLeft > right.fov.angleLeft,
              "the left eye sees the screen further to its right");
        check(near(left.fov.angleUp, -left.fov.angleDown) && near(left.fov.angleUp, std::atan(1.0125f / 3.0f), 1e-3f),
              "the screen's height comes from its shape");
        check(!ngb::vr::screenLayerView(screen, 3.6f, 2.0f, {0, 1.5f, -6.0f}, left), "an eye behind the screen is refused");

        // The game's D3D camera, left-handed: x right, +z forward.
        ngb::vr::NativeCamera native{};
        native.view = {1,0,0,0, 0,1,0,0, 0,0,1,0, 2,3,4,1};
        native.projection = {1.2f,0,0,0, 0,1.6f,0,0, 0,0,1.001f,1, 0,0,-0.1f,0};
        auto ndc = [](const ngb::vr::NativeCamera& c, std::array<float,3> p) {
            float v[4]{}, out[4]{};
            for (int k = 0; k < 4; ++k) v[k] = p[0]*c.view[0*4+k] + p[1]*c.view[1*4+k] + p[2]*c.view[2*4+k] + c.view[12+k];
            for (int k = 0; k < 4; ++k) out[k] = v[0]*c.projection[k] + v[1]*c.projection[4+k] + v[2]*c.projection[8+k] + v[3]*c.projection[12+k];
            return std::array<float,2>{out[0]/out[3], out[1]/out[3]};
        };
        ngb::vr::NativeCamera eyes[2];
        check(ngb::vr::makeCinemaEye(native, 0, 0.032f, 3.0f, eyes[0]) && ngb::vr::makeCinemaEye(native, 1, 0.032f, 3.0f, eyes[1]),
              "both cinema eyes are made");
        const auto onScreen = ndc(native, {-2, -3, -1}), l0 = ndc(eyes[0], {-2, -3, -1}), r0 = ndc(eyes[1], {-2, -3, -1});
        check(near(l0[0], onScreen[0]) && near(r0[0], onScreen[0]) && near(l0[1], onScreen[1]),
              "what is 3 m from the camera sits on the screen in both eyes");
        const auto lf = ndc(eyes[0], {-2, -3, 26}), rf = ndc(eyes[1], {-2, -3, 26});
        check(lf[0] < rf[0] && near(lf[1], rf[1]), "farther things sit behind the screen, with no vertical disparity");
        const auto ln = ndc(eyes[0], {-2, -3, -3}), rn = ndc(eyes[1], {-2, -3, -3});
        check(ln[0] > rn[0], "nearer things come out in front of it");
        check(!ngb::vr::makeCinemaEye(native, 2, 0.032f, 3.0f, eyes[0]), "only two eyes");

        // 2026-12-02: the stereo follows each shot's depth.
        ngb::vr::CinemaStereoLimits limits;
        const float focal = 1.2f, inf = std::numeric_limits<float>::infinity();
        // The disparity formula agrees with the eyes' own pictures: a point 30
        // units out, seen from 3 m away on a 3.6 m screen.
        const float measured = std::atan(0.5f * (rf[0] - lf[0]) * 3.6f / 3.0f) * 57.29578f;
        check(near(ngb::vr::cinemaDisparityDegrees(0.032f, 3.0f, 30.0f, focal, limits), measured, 1e-3f),
              "the disparity at the viewer matches the cinema eyes");
        std::vector<float> depths;
        std::vector<uint8_t> middle;
        auto shot = [&](float nearest, float subject, float furthest, bool sky) {
            depths.clear(); middle.clear();
            for (int i = 0; i < 10; ++i) { depths.push_back(nearest); middle.push_back(0); }
            for (int i = 0; i < 80; ++i) { depths.push_back(nearest + (furthest - nearest) * float(i) / 79.0f); middle.push_back(0); }
            for (int i = 0; i < 10; ++i) { depths.push_back(furthest); middle.push_back(0); }
            for (int i = 0; i < 100; ++i) { depths.push_back(subject); middle.push_back(1); }
            for (int i = 0; i < (sky ? 20 : 0); ++i) { depths.push_back(inf); middle.push_back(0); }
            depths.push_back(-1); middle.push_back(1);   // behind the camera: never a sample
            return ngb::vr::cinemaDepthFrom(depths.data(), middle.data(), depths.size());
        };
        // A close-up: a face 0.6 units out, a shoulder at 0.45, a wall at 4.
        const auto close = shot(0.45f, 0.6f, 4.0f, false);
        check(close.valid && near(close.subjectUnits, 0.6f) && near(close.nearUnits, 0.45f) && near(close.farUnits, 4.0f) &&
              !close.farIsSky, "a close-up's depth: the face is the subject");
        float h = 0, c = 0;
        check(ngb::vr::cinemaStereoTarget(close, focal, limits, h, c), "a close-up has stereo");
        check(near(c, 0.6f) && h < 0.032f && h > 0.002f, "the face sits on the screen with less separation");
        check(ngb::vr::cinemaDisparityDegrees(h, c, close.nearUnits, focal, limits) >= -0.4001f &&
              ngb::vr::cinemaDisparityDegrees(h, c, close.farUnits, focal, limits) <= 1.0001f,
              "the close-up stays inside the limits");
        check(ngb::vr::cinemaDisparityDegrees(0.032f, 3.0f, close.nearUnits, focal, limits) < -3.0f,
              "round 8's fixed stereo put that shoulder over 3 degrees in front");
        // A wide shot with sky converges at the screen's 3 m, as round 8 did.
        const auto wide = shot(6.0f, 20.0f, 80.0f, true);
        check(wide.farIsSky && ngb::vr::cinemaStereoTarget(wide, focal, limits, h, c) && near(c, 3.0f) && near(h, 0.032f),
              "a wide shot keeps the full separation behind the screen");
        // Shots: snap at a cut (flat until the depth is read), ease within one.
        ngb::vr::CinemaStereo stereo;
        stereo.update(7, nullptr, focal, limits, 0.0139f);
        check(stereo.half == 0, "a new shot is flat until its depth is read");
        stereo.update(7, &wide, focal, limits, 0.0139f);
        check(near(stereo.half, 0.032f) && near(stereo.convergence(), 3.0f, 1e-3f), "then it snaps to its own depth");
        stereo.update(7, &close, focal, limits, 0.0139f);
        check(stereo.convergence() < 2.9f && stereo.convergence() > 2.0f, "within a shot it eases");
        check(ngb::vr::cinemaDisparityDegrees(stereo.half, stereo.convergence(), close.nearUnits, focal, limits) >= -0.4001f &&
              ngb::vr::cinemaDisparityDegrees(stereo.half, stereo.convergence(), close.farUnits, focal, limits) <= 1.0001f,
              "easing never holds more depth than the limits allow now");
        stereo.update(8, &close, focal, limits, 0.0139f);
        check(near(stereo.convergence(), 0.6f, 1e-3f), "a cut snaps to the new shot's depth");
    }
}

int main()
{
    checkCinema();
    checkPresentation(13'888'889, "72 Hz");
    checkPresentation(11'111'111, "90 Hz");
    checkTiming();
    checkMatrices();
    checkNativeCamera();
    checkVisibility();
    checkHudPlacement();
    checkWaitedFrame();
    checkInjectedFrameLoop();
    if (failures != 0)
    {
        std::fprintf(stderr, "%d host check(s) failed\n", failures);
        return 1;
    }
    std::puts("NGB VR bridge host checks passed");
    return 0;
}
