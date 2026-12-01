#include "vr/recenter.h"
#include <cmath>

namespace ngb::vr {
namespace {
float yaw(const Pose& p) {
    const auto& q = p.orientation;
    return std::atan2(2 * (q[3]*q[1] + q[0]*q[2]), 1 - 2*(q[0]*q[0] + q[1]*q[1]));
}
std::array<float,3> rotate(float angle, const std::array<float,3>& p) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {c*p[0]+s*p[2], p[1], -s*p[0]+c*p[2]};
}
}
Pose recenteredSpace(const Pose& space, const Pose& anchor, const LocatedViews& views) {
    const float delta = yaw(views.eyes[0].pose) - yaw(anchor);
    const auto rotated = rotate(delta, anchor.positionMeters);
    std::array<float,3> offset{};
    for (int n : {0, 2}) offset[n] = (views.eyes[0].pose.positionMeters[n] +
                                    views.eyes[1].pose.positionMeters[n])*.5f - rotated[n];
    const float old_yaw = yaw(space);
    offset = rotate(old_yaw, offset);
    Pose result = space;
    for (int n = 0; n < 3; ++n) result.positionMeters[n] += offset[n];
    result.orientation = {0, std::sin((old_yaw + delta)*.5f), 0, std::cos((old_yaw + delta)*.5f)};
    return result;
}
}
