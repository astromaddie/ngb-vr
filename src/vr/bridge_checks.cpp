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

int main()
{
    checkTiming();
    checkMatrices();
    checkInjectedFrameLoop();
    if (failures != 0)
    {
        std::fprintf(stderr, "%d host check(s) failed\n", failures);
        return 1;
    }
    std::puts("NGB VR bridge host checks passed");
    return 0;
}
