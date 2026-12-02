#include "vr/bridge.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace ngb::vr
{
    namespace {
        std::array<float,3> rotate(const std::array<float,4>& q, const std::array<float,3>& v) noexcept {
            // v + 2w(q x v) + 2 q x (q x v)
            const float x=q[0], y=q[1], z=q[2], w=q[3];
            const std::array<float,3> t{2*(y*v[2]-z*v[1]), 2*(z*v[0]-x*v[2]), 2*(x*v[1]-y*v[0])};
            return {v[0]+w*t[0]+y*t[2]-z*t[1], v[1]+w*t[1]+z*t[0]-x*t[2], v[2]+w*t[2]+x*t[1]-y*t[0]};
        }
    }

    bool uprightQuad(const std::array<float,3>& from, const std::array<float,3>& direction, float distanceMeters,
                     Pose& out) noexcept {
        const float length = std::sqrt(direction[0]*direction[0]+direction[1]*direction[1]+direction[2]*direction[2]);
        if (!std::isfinite(length) || length < 1e-6f || !std::isfinite(distanceMeters) || distanceMeters <= 0) return false;
        const std::array<float,3> f{direction[0]/length, direction[1]/length, direction[2]/length};
        const float yaw = std::atan2(-f[0], -f[2]);
        const float pitch = std::asin(std::clamp(f[1], -1.0f, 1.0f));
        const float cy = std::cos(yaw*0.5f), sy = std::sin(yaw*0.5f), cp = std::cos(pitch*0.5f), sp = std::sin(pitch*0.5f);
        // yaw about +Y, then pitch about the turned +X
        out.orientation = {cy*sp, sy*cp, -sy*sp, cy*cp};
        for (int i=0;i<3;++i) out.positionMeters[size_t(i)] = from[size_t(i)] + f[size_t(i)]*distanceMeters;
        for (float v : out.positionMeters) if (!std::isfinite(v)) return false;
        return true;
    }

    bool hudQuadPose(const LocatedViews& views, float distanceMeters, Pose& out) noexcept {
        if (views.count != 2) return false;
        std::array<float,3> middle{};
        for (int i=0;i<3;++i)
            middle[size_t(i)] = (views.eyes[0].pose.positionMeters[size_t(i)]+views.eyes[1].pose.positionMeters[size_t(i)])*0.5f;
        return uprightQuad(middle, rotate(views.eyes[0].pose.orientation, {0,0,-1}), distanceMeters, out);
    }

    bool aimQuadPose(const Pose& origin, float rightTan, float downTan, float distanceMeters, Pose& out) noexcept {
        if (!std::isfinite(rightTan) || !std::isfinite(downTan)) return false;
        return uprightQuad(origin.positionMeters, rotate(origin.orientation, {rightTan, -downTan, -1.0f}), distanceMeters, out);
    }

    bool yawAnchor(const LocatedViews& views, float distanceMeters, Pose& out) noexcept {
        if (views.count != 2) return false;
        std::array<float,3> middle{};
        for (int i=0;i<3;++i)
            middle[size_t(i)] = (views.eyes[0].pose.positionMeters[size_t(i)]+views.eyes[1].pose.positionMeters[size_t(i)])*0.5f;
        auto forward = rotate(views.eyes[0].pose.orientation, {0,0,-1});
        forward[1] = 0;
        if (forward[0]*forward[0] + forward[2]*forward[2] < 1e-6f) forward = {0,0,-1};   // looking straight up or down
        return uprightQuad(middle, forward, distanceMeters, out);
    }

    bool screenLayerView(const Pose& screen, float width, float height, const std::array<float,3>& eye, View& out) noexcept {
        if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0) return false;
        const auto& q = screen.orientation;
        const std::array<float,4> inverse{-q[0], -q[1], -q[2], q[3]};
        const std::array<float,3> offset{eye[0]-screen.positionMeters[0], eye[1]-screen.positionMeters[1], eye[2]-screen.positionMeters[2]};
        const auto local = rotate(inverse, offset);   // the eye in the screen's frame; +Z is in front of it
        const float d = local[2];
        if (!std::isfinite(d) || d < 0.05f) return false;
        out.pose.orientation = q;
        out.pose.positionMeters = eye;
        out.fov.angleLeft = std::atan((-0.5f*width - local[0]) / d);
        out.fov.angleRight = std::atan((0.5f*width - local[0]) / d);
        out.fov.angleUp = std::atan((0.5f*height - local[1]) / d);
        out.fov.angleDown = std::atan((-0.5f*height - local[1]) / d);
        return std::isfinite(out.fov.angleLeft) && std::isfinite(out.fov.angleRight) &&
               std::isfinite(out.fov.angleUp) && std::isfinite(out.fov.angleDown);
    }

    bool makeCinemaEye(const NativeCamera& native, uint32_t eye, float half, float convergence, NativeCamera& out) noexcept {
        if (eye > 1 || !std::isfinite(half) || !std::isfinite(convergence) || convergence <= 0) return false;
        if (std::abs(native.projection[11]) < 0.5f || std::abs(native.projection[15]) > 0.001f) return false;
        out = native;
        // Row vectors: the eye moves ex along view-space x, so x' = x - ex.
        const float ex = eye ? half : -half;
        for (int r = 0; r < 4; ++r) out.view[r*4+0] -= ex * native.view[r*4+3];
        // Shift the picture by s in NDC: x_clip' = x_clip + s * w. A point
        // straight ahead at the convergence distance lands where it did.
        const float s = ex * native.projection[0] / convergence;
        for (int r = 0; r < 4; ++r) out.projection[r*4+0] += s * native.projection[r*4+3];
        for (float v : out.view) if (!std::isfinite(v)) return false;
        for (float v : out.projection) if (!std::isfinite(v)) return false;
        return true;
    }

    CinemaDepth cinemaDepthFrom(const float* depths, const uint8_t* central, std::size_t count) noexcept {
        CinemaDepth out;
        std::vector<float> all, middle;
        std::size_t sky = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const float z = depths[i];
            if (!(z > 0)) continue;   // behind the camera or not a number: not a sample
            if (!std::isfinite(z)) { ++sky; continue; }
            all.push_back(z);
            if (central && central[i]) middle.push_back(z);
        }
        out.samples = uint32_t(all.size() + sky);
        if (all.size() < 8) return out;
        std::sort(all.begin(), all.end());
        std::sort(middle.begin(), middle.end());
        auto at = [](const std::vector<float>& v, float q) { return v[std::min(v.size() - 1, std::size_t(q * float(v.size())))]; };
        // The nearest few percent can be a stray edge; the subject is what
        // fills the middle of the picture.
        out.nearUnits = at(all, 0.02f);
        out.subjectUnits = middle.size() >= 8 ? at(middle, 0.5f) : at(all, 0.5f);
        out.farUnits = at(all, 0.98f);
        out.farIsSky = sky * 50 > out.samples;
        out.valid = true;
        return out;
    }

    float cinemaDisparityDegrees(float half, float convergence, float depth, float focalX,
                                 const CinemaStereoLimits& limits) noexcept {
        // R - L in NDC is 2 h f (1/C - 1/z); the picture spans the screen's
        // width, seen from its distance.
        const float inverse = std::isfinite(depth) && depth > 0 ? 1.0f / depth : 0.0f;
        const float ndc = 2.0f * half * focalX * (1.0f / convergence - inverse);
        return std::atan(0.5f * ndc * limits.screenWidthMeters / limits.screenDistanceMeters) * 57.29578f;
    }

    namespace {
        // Radians at the viewer per unit of h (1/C - 1/z).
        float cinemaGain(float focalX, const CinemaStereoLimits& limits) noexcept {
            return limits.screenWidthMeters * focalX / limits.screenDistanceMeters;
        }
        // The largest half separation, at most h, that keeps a depth range in the limits.
        float cinemaFit(float h, float vergence, const CinemaDepth& depth, float gain, const CinemaStereoLimits& limits) noexcept {
            const float crossed = 1.0f / depth.nearUnits - vergence;
            const float uncrossed = vergence - (depth.farIsSky ? 0.0f : 1.0f / depth.farUnits);
            if (crossed > 0) h = std::min(h, limits.crossedDegrees / 57.29578f / (gain * crossed));
            if (uncrossed > 0) h = std::min(h, limits.uncrossedDegrees / 57.29578f / (gain * uncrossed));
            return std::max(h, 0.0f);
        }
    }

    bool cinemaStereoTarget(const CinemaDepth& depth, float focalX, const CinemaStereoLimits& limits,
                            float& half, float& convergence) noexcept {
        if (!depth.valid || !(depth.nearUnits > 0) || !(depth.subjectUnits > 0) || !(depth.farUnits > 0) ||
            !std::isfinite(focalX) || focalX <= 0)
            return false;
        convergence = std::clamp(std::min(depth.subjectUnits, limits.farConvergenceUnits), 0.01f, 1e5f);
        half = cinemaFit(limits.maxHalfUnits, 1.0f / convergence, depth, cinemaGain(focalX, limits), limits);
        return std::isfinite(half) && std::isfinite(convergence);
    }

    void CinemaStereo::update(uint32_t shotId, const CinemaDepth* depth, float focalX, const CinemaStereoLimits& limits,
                              float seconds) noexcept {
        float h = 0, c = 0;
        const bool target = depth && cinemaStereoTarget(*depth, focalX, limits, h, c);
        if (shotId != shot) {
            shot = shotId;
            measured = false;
            half = 0;
        }
        if (!target) return;
        if (!measured) {
            half = h; vergence = 1.0f / c; measured = true;
            return;
        }
        const float a = 1.0f - std::exp(-std::clamp(seconds, 0.0f, 0.2f) / 0.4f);
        half += (h - half) * a;
        vergence += (1.0f / c - vergence) * a;
        // Easing never holds more depth than the limits allow now (a dolly in).
        half = std::min(half, cinemaFit(half, vergence, *depth, cinemaGain(focalX, limits), limits) * 1.0001f);
    }

    bool visibleSphere(const NativeCamera& camera, const std::array<float,4>& sphere) noexcept {
        // D3D row-vector clip planes. A negative radius is the game's uncullable marker.
        if (sphere[3]<0) return true;
        std::array<float,16> vp{};
        for (int r=0;r<4;++r) for (int c=0;c<4;++c) for (int k=0;k<4;++k)
            vp[r*4+c]+=camera.view[r*4+k]*camera.projection[k*4+c];
        for (int plane=0;plane<6;++plane) {
            std::array<float,4> p{};
            for (int r=0;r<4;++r) {
                const float w=vp[r*4+3];
                p[r]=plane==4 ? vp[r*4+2] : plane==5 ? w-vp[r*4+2] :
                    w+(plane&1 ? -1.f : 1.f)*vp[r*4+plane/2];
            }
            const float d=p[0]*sphere[0]+p[1]*sphere[1]+p[2]*sphere[2]+p[3];
            const float radius=sphere[3]*std::sqrt(p[0]*p[0]+p[1]*p[1]+p[2]*p[2]);
            if (std::isfinite(d) && std::isfinite(radius) && d < -radius) return false;
        }
        return true;
    }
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

    int64_t PresentClock::sample(const FrameTiming &timing) noexcept
    {
        // Display and monotonic clocks advance together; their offset is the
        // runtime's lead plus how late the wait returned. The earliest return
        // is the steadiest, so keep the largest offset, let it drift slowly.
        periodNs = timing.predictedDisplayPeriodNs;
        if (timing.waitedMonotonicNs) {
            const int64_t lead = timing.predictedDisplayTimeNs - timing.waitedMonotonicNs;
            leadNs = started ? std::max(lead, leadNs - 20'000) : lead;
            started = true;
        }
        return timing.predictedDisplayTimeNs - leadNs - delayNs;
    }

    void PresentClock::observe(int64_t sampleNs, int64_t newestNs) noexcept
    {
        constexpr int64_t margin = 3'000'000, least = 8'000'000, most = 100'000'000, stall = 60'000'000;
        if (newestNs != lastNewestNs) {
            // A new frame: how late after its vblank it arrived, and how far it
            // is from the frame before. The next frame needs both covered. A load
            // or a hold is a stall, not lateness; it never raises the delay.
            const int64_t late = sampleNs + delayNs - newestNs, spacing = newestNs - lastNewestNs;
            if (lastNewestNs && late >= 0 && late < stall && spacing > 0 && spacing < stall) {
                // It stays the newest until one display frame before the next
                // frame is first seen, so that's what the delay must cover.
                needs[needAt] = late + spacing - periodNs;
                needAt = (needAt + 1) % needs.size();
                needCount = std::min(needCount + 1, needs.size());
            }
            lastNewestNs = newestNs;
        }
        if (!needCount) return;
        // The 95th percentile, not the worst: a renderer hitch now and then
        // shows the newest frame twice rather than delaying every frame for it.
        std::array<int64_t, 60> sorted;
        std::copy(needs.begin(), needs.begin() + std::ptrdiff_t(needCount), sorted.begin());
        const std::size_t at = needCount * 95 / 100;
        std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(at), sorted.begin() + std::ptrdiff_t(needCount));
        const int64_t need = sorted[at];
        const int64_t target = std::clamp(need + margin, least, most);
        // At most 1 ms a frame up and 0.6 ms down, so the game's motion never
        // jumps and the delay is back down within a second or two of a hitch
        // (the game runs about 4% slow while it comes down).
        if (target > delayNs) delayNs = std::min(target, delayNs + 1'000'000);
        else delayNs = std::max(target, delayNs - 600'000);
    }

    PresentPick pickPresent(const int64_t *stamps, std::size_t count, int64_t sample) noexcept
    {
        PresentPick pick;
        if (!stamps || count == 0) return pick;
        if (sample >= stamps[count - 1]) {
            pick.newer = int(count - 1);
            pick.reason = PickReason::Newest;
            return pick;
        }
        if (sample < stamps[0]) {
            pick.newer = 0;
            pick.reason = PickReason::Oldest;
            return pick;
        }
        std::size_t i = 1;
        while (i < count && stamps[i] <= sample) ++i;
        pick.older = int(i - 1);
        pick.newer = int(i);
        const int64_t span = stamps[i] - stamps[i - 1];
        if (span <= 0) {
            pick.older = -1;
            pick.reason = PickReason::Equal;
            return pick;
        }
        pick.fraction = std::clamp(float(double(sample - stamps[i - 1]) / double(span)), 0.0f, 1.0f);
        pick.reason = PickReason::Blend;
        return pick;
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

    bool makeNativeEye(const NativeCamera &native, const Pose &origin, const View &eye,
                       float worldUnitsPerMeter, NativeCamera &out) noexcept
    {
        View center = eye;
        if (std::abs(std::abs(native.projection[11]) - 1.0f) > 0.001f ||
            std::abs(native.projection[15]) > 0.001f) return false;
        center.pose = origin;
        EyeMatrices eyeMatrices, originMatrices;
        if (!makeEyeMatrices(eye, worldUnitsPerMeter, 1.0f, 2.0f, eyeMatrices) ||
            !makeEyeMatrices(center, worldUnitsPerMeter, 1.0f, 2.0f, originMatrices)) return false;
        auto multiply = [](const auto &a, const auto &b) {
            std::array<float, 16> c{};
            for (int r = 0; r < 4; ++r) for (int col = 0; col < 4; ++col)
                for (int k = 0; k < 4; ++k) c[r * 4 + col] += a[r * 4 + k] * b[k * 4 + col];
            return c;
        };
        // Invert the rigid origin view. Interpreting these column-major XR
        // arrays as row matrices transposes them, matching the game's convention.
        std::array<float, 16> originPose{};
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c)
            originPose[r * 4 + c] = originMatrices.view[c * 4 + r];
        originPose[15] = 1;
        for (int c = 0; c < 3; ++c) for (int k = 0; k < 3; ++k)
            originPose[12 + c] -= originMatrices.view[12 + k] * originPose[k * 4 + c];
        auto relative = multiply(originPose, eyeMatrices.view);
        const float handed = native.projection[11] >= 0 ? 1.0f : -1.0f;
        const float sign[] = {1, 1, -handed, 1};
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c)
            relative[r * 4 + c] *= sign[r] * sign[c];
        out.view = multiply(native.view, relative);
        out.projection = {};
        const float left = std::tan(eye.fov.angleLeft), right = std::tan(eye.fov.angleRight);
        const float up = std::tan(eye.fov.angleUp), down = std::tan(eye.fov.angleDown);
        out.projection[0] = 2.0f / (right - left);
        out.projection[5] = 2.0f / (up - down); // the renderer already uses a negative Vulkan viewport
        out.projection[8] = -handed * (right + left) / (right - left);
        out.projection[9] = -handed * (up + down) / (up - down);
        out.projection[10] = native.projection[10];
        out.projection[11] = native.projection[11];
        out.projection[14] = native.projection[14];
        for (float v : out.view) if (!finite(v)) return false;
        for (float v : out.projection) if (!finite(v)) return false;
        return true;
    }

    bool makeClipCorrection(const NativeCamera &native, const NativeCamera &eye,
                            std::array<float, 16> &out) noexcept
    {
        // Invert the exact camera kept with this draw, in double precision.
        // Position stays homogeneous, including at and behind the eye plane.
        double rows[4][8]{}, to[4][4]{};
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
            for (int k = 0; k < 4; ++k) {
                rows[r][c] += double(native.view[r * 4 + k]) * native.projection[k * 4 + c];
                to[r][c] += double(eye.view[r * 4 + k]) * eye.projection[k * 4 + c];
            }
            if (!std::isfinite(rows[r][c]) || !std::isfinite(to[r][c])) return false;
            rows[r][c + 4] = r == c ? 1 : 0;
        }
        for (int c = 0; c < 4; ++c) {
            int pivot = c;
            for (int r = c + 1; r < 4; ++r)
                if (std::abs(rows[r][c]) > std::abs(rows[pivot][c])) pivot = r;
            if (std::abs(rows[pivot][c]) < 1e-12) return false;
            for (int k = 0; k < 8; ++k) std::swap(rows[c][k], rows[pivot][k]);
            const double divisor = rows[c][c];
            for (double &value : rows[c]) value /= divisor;
            for (int r = 0; r < 4; ++r) if (r != c) {
                const double factor = rows[r][c];
                for (int k = 0; k < 8; ++k) rows[r][k] -= factor * rows[c][k];
            }
        }
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
            double value = 0;
            for (int k = 0; k < 4; ++k) value += rows[r][k + 4] * to[k][c];
            out[r * 4 + c] = float(value);
            if (!finite(out[r * 4 + c])) return false;
        }
        if (native.view == eye.view && native.projection == eye.projection) {
            out.fill(0);
            out[0] = out[5] = out[10] = out[15] = 1;
        }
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
        return runWaitedFrame(xr, result.context.timing, render, user, worldUnitsPerMeter, nearPlane, farPlane);
    }

    FrameResult runWaitedFrame(XrInterface &xr, const FrameTiming &timing, RenderFrame render, void *user,
                              float worldUnitsPerMeter, float nearPlane, float farPlane)
    {
        FrameResult result{};
        result.context.timing = timing;
        if (!xr.beginFrame())
        {
            result.status = FrameStatus::BeginFailed;
            return result;
        }

        const bool validTiming = result.context.timing.predictedDisplayTimeNs > 0 &&
                                 result.context.timing.predictedDisplayPeriodNs > 0;
        LocatedViews views{};
        const bool located = validTiming && xr.locateViews(result.context.timing.predictedDisplayTimeNs, views);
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
        if (!xr.endFrame(projection)) {
            result.submittedProjection = false;
            result.status = FrameStatus::EndFailed;
        }
        return result;
    }
}
