#pragma once
#include "vr/bridge.h"

namespace ngb::vr {
// Move LOCAL space so the current head yaw and horizontal midpoint return to
// the renderer's first-world calibration. Native camera and head height stay.
Pose recenteredSpace(const Pose& space, const Pose& anchor, const LocatedViews& views);
}
