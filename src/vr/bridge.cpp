#include "vr/bridge.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ngb::vr
{
    namespace
    {
        bool finite(float value) noexcept { return std::isfinite(value); }

        bool validView(const View &view, float worldUnitsPerMeter, float nearPlane, float farPlane) noexcept
        {
            if (!finite(worldUnitsPerMeter) || worldUnitsPerMeter <= 0.0f || !finite(nearPlane) || nearPlane <= 0.0f ||
                !finite(farPlane) || farPlane <= nearPlane)
                return false;
            for (float value : view.pose.orientation)
                if (!finite(value))
                    return false;
            for (float value : view.pose.positionMeters)
                if (!finite(value))
                    return false;
            const float angles[] = {view.fov.angleLeft, view.fov.angleRight, view.fov.angleUp, view.fov.angleDown};
            for (float value : angles)
                if (!finite(value) || value <= -1.5707962f || value >= 1.5707962f)
                    return false;
            if (view.fov.angleLeft >= view.fov.angleRight || view.fov.angleDown >= view.fov.angleUp)
                return false;
            return true;
        }
    }

    int64_t predictDisplayTime(int64_t displayTimeNs, int64_t displayPeriodNs, uint32_t framesAhead) noexcept
    {
        if (displayPeriodNs <= 0 || framesAhead == 0)
            return displayTimeNs;

        const int64_t max = std::numeric_limits<int64_t>::max();
        if (framesAhead > static_cast<uint64_t>(max / displayPeriodNs))
            return max;
        const int64_t offset = displayPeriodNs * static_cast<int64_t>(framesAhead);
        if (displayTimeNs > max - offset)
            return max;
        return displayTimeNs + offset;
    }

    float metersToWorld(float meters, float worldUnitsPerMeter) noexcept
    {
        return meters * worldUnitsPerMeter;
    }

    bool makeEyeMatrices(const View &view, float worldUnitsPerMeter, float nearPlane, float farPlane,
                         EyeMatrices &matrices) noexcept
    {
        if (!validView(view, worldUnitsPerMeter, nearPlane, farPlane))
            return false;

        const float qx0 = view.pose.orientation[0];
        const float qy0 = view.pose.orientation[1];
        const float qz0 = view.pose.orientation[2];
        const float qw0 = view.pose.orientation[3];
        const float qLength = std::sqrt(qx0 * qx0 + qy0 * qy0 + qz0 * qz0 + qw0 * qw0);
        if (!finite(qLength) || qLength <= 1.0e-8f)
            return false;

        // The view rotates by the inverse of the OpenXR eye orientation.
        const float x = -qx0 / qLength;
        const float y = -qy0 / qLength;
        const float z = -qz0 / qLength;
        const float w = qw0 / qLength;
        const float rotation[3][3] = {
            {1.0f - 2.0f * (y * y + z * z), 2.0f * (x * y - z * w), 2.0f * (x * z + y * w)},
            {2.0f * (x * y + z * w), 1.0f - 2.0f * (x * x + z * z), 2.0f * (y * z - x * w)},
            {2.0f * (x * z - y * w), 2.0f * (y * z + x * w), 1.0f - 2.0f * (x * x + y * y)},
        };

        matrices.view.fill(0.0f);
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 3; ++column)
                matrices.view[column * 4 + row] = rotation[row][column];
        matrices.view[15] = 1.0f;

        const float px = metersToWorld(view.pose.positionMeters[0], worldUnitsPerMeter);
        const float py = metersToWorld(view.pose.positionMeters[1], worldUnitsPerMeter);
        const float pz = metersToWorld(view.pose.positionMeters[2], worldUnitsPerMeter);
        if (!finite(px) || !finite(py) || !finite(pz))
            return false;
        matrices.view[12] = -(rotation[0][0] * px + rotation[0][1] * py + rotation[0][2] * pz);
        matrices.view[13] = -(rotation[1][0] * px + rotation[1][1] * py + rotation[1][2] * pz);
        matrices.view[14] = -(rotation[2][0] * px + rotation[2][1] * py + rotation[2][2] * pz);

        const float left = std::tan(view.fov.angleLeft);
        const float right = std::tan(view.fov.angleRight);
        const float up = std::tan(view.fov.angleUp);
        const float down = std::tan(view.fov.angleDown);
        const float width = right - left;
        const float height = up - down;
        if (!finite(width) || !finite(height) || width <= 0.0f || height <= 0.0f)
            return false;

        matrices.projection.fill(0.0f);
        matrices.projection[0] = 2.0f / width;
        matrices.projection[5] = -2.0f / height;
        matrices.projection[8] = (right + left) / width;
        matrices.projection[9] = -(up + down) / height;
        matrices.projection[10] = farPlane / (nearPlane - farPlane);
        matrices.projection[11] = -1.0f;
        matrices.projection[14] = (farPlane * nearPlane) / (nearPlane - farPlane);
        for (float value : matrices.view)
            if (!finite(value))
                return false;
        for (float value : matrices.projection)
            if (!finite(value))
                return false;
        return true;
    }

    FrameResult runFrame(XrInterface &xr, RenderFrame render, void *user, float worldUnitsPerMeter,
                         float nearPlane, float farPlane)
    {
        FrameResult result{};
        if (!xr.waitFrame(result.context.timing))
        {
            result.status = FrameStatus::WaitFailed;
            return result;
        }
        if (!xr.beginFrame())
        {
            result.status = FrameStatus::BeginFailed;
            return result;
        }

        const bool validTiming = result.context.timing.predictedDisplayTimeNs > 0 &&
                                 result.context.timing.predictedDisplayPeriodNs > 0;
        LocatedViews views{};
        const bool located = xr.locateViews(result.context.timing.predictedDisplayTimeNs, views);
        bool readyToRender = false;
        if (validTiming && located && views.count == 2)
        {
            result.context.views = views;
            readyToRender = makeEyeMatrices(views.eyes[0], worldUnitsPerMeter, nearPlane, farPlane,
                                            result.context.eyes[0]) &&
                            makeEyeMatrices(views.eyes[1], worldUnitsPerMeter, nearPlane, farPlane,
                                            result.context.eyes[1]);
            result.hasContext = readyToRender;
        }

        if (!validTiming)
            result.status = FrameStatus::InvalidFrame;
        else if (!located || views.count != 2)
            result.status = FrameStatus::LocateFailed;
        else if (!readyToRender)
            result.status = FrameStatus::InvalidFrame;
        else if (!result.context.timing.shouldRender || render == nullptr)
            result.status = FrameStatus::Empty;
        else if (render(user, result.context))
        {
            result.submittedProjection = true;
            result.status = FrameStatus::Presented;
        }
        else
            result.status = FrameStatus::Empty;

        const FrameContext *projection = result.submittedProjection ? &result.context : nullptr;
        if (!xr.endFrame(projection))
            result.status = FrameStatus::EndFailed;
        return result;
    }
}
