#pragma once
#include <openxr/openxr.h>

namespace ngb::vr {
bool attachInput(PFN_xrGetInstanceProcAddr, XrInstance, XrSession);
// The renderer owns all XR calls. Sampling and output happen once per display
// token; game threads only read the synchronized Xbox snapshot.
bool sampleInput(XrSessionState, XrTime, bool deskGuard, bool& recenter);
void suspendInput();
void destroyInput();
void logInputBindings();
}
