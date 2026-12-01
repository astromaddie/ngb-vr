#define XR_NO_PROTOTYPES
#include "vr/openxr_input.h"
#include "vr/input.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {
unsigned checks, attached, pulses, stops;
bool focus = true, menu = false;
struct Action { std::string name; XrActionType type; XrPath binding{}; bool active = true; float x{}, y{}; };
std::vector<Action> actions(1);
std::vector<std::string> paths(1);
std::set<std::string> localized;
void require(bool value, const char* why) {
    ++checks;
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}
size_t id(XrAction a) { return reinterpret_cast<uintptr_t>(a); }
XrResult XRAPI_PTR createSet(XrInstance, const XrActionSetCreateInfo*, XrActionSet* out) {
    *out = reinterpret_cast<XrActionSet>(1); return XR_SUCCESS;
}
XrResult XRAPI_PTR destroySet(XrActionSet) { return XR_SUCCESS; }
XrResult XRAPI_PTR createAction(XrActionSet, const XrActionCreateInfo* in, XrAction* out) {
    require(localized.insert(in->localizedActionName).second, "unique localized action names");
    for (const auto& a : actions) require(a.name != in->actionName, "unique action names");
    *out = reinterpret_cast<XrAction>(actions.size());
    actions.push_back({in->actionName, in->actionType}); return XR_SUCCESS;
}
XrResult XRAPI_PTR stringPath(XrInstance, const char* name, XrPath* out) {
    auto at = std::find(paths.begin(), paths.end(), name);
    if (at == paths.end()) { *out = paths.size(); paths.push_back(name); }
    else *out = at - paths.begin();
    return XR_SUCCESS;
}
XrResult XRAPI_PTR pathString(XrInstance, XrPath path, uint32_t cap, uint32_t* count, char* out) {
    *count = uint32_t(paths[path].size()+1);
    if (cap) std::snprintf(out, cap, "%s", paths[path].c_str());
    return XR_SUCCESS;
}
XrResult XRAPI_PTR suggest(XrInstance, const XrInteractionProfileSuggestedBinding* info) {
    require(paths[info->interactionProfile] == "/interaction_profiles/valve/frame_controller_valve", "Frame profile");
    const std::set<std::string> common = {"/input/bumper/click", "/input/thumbstick/click", "/input/thumbstick",
        "/input/trigger/value", "/input/squeeze/value", "/output/haptic"};
    const std::set<std::string> left = {"/input/view/click", "/input/dpad_up/click", "/input/dpad_down/click",
        "/input/dpad_left/click", "/input/dpad_right/click"};
    const std::set<std::string> right = {"/input/menu/click", "/input/a/click", "/input/b/click", "/input/x/click", "/input/y/click"};
    for (unsigned n = 0; n < info->countSuggestedBindings; ++n) {
        const auto& b = info->suggestedBindings[n];
        const auto& p = paths[b.binding];
        const bool l = p.starts_with("/user/hand/left/");
        require(l || p.starts_with("/user/hand/right/"), "hand path");
        const auto component = p.substr(l ? 15 : 16);
        require(common.count(component) || (l ? left : right).count(component), "supported Frame component");
        actions[id(b.action)].binding = b.binding;
    }
    require(info->countSuggestedBindings == 22, "full split pad and haptics bound");
    return XR_SUCCESS;
}
XrResult XRAPI_PTR attach(XrSession, const XrSessionActionSetsAttachInfo* info) {
    require(info->countActionSets == 1 && ++attached == 1, "attach action set exactly once"); return XR_SUCCESS;
}
XrResult XRAPI_PTR sync(XrSession, const XrActionsSyncInfo* info) {
    require(info->countActiveActionSets == 1, "one sync set");
    return focus ? XR_SUCCESS : XR_SESSION_NOT_FOCUSED;
}
XrResult XRAPI_PTR boolean(XrSession, const XrActionStateGetInfo* in, XrActionStateBoolean* out) {
    const auto& a = actions[id(in->action)];
    require(a.type == XR_ACTION_TYPE_BOOLEAN_INPUT, "query Boolean type");
    out->isActive = a.active; out->currentState = a.x != 0; return XR_SUCCESS;
}
XrResult XRAPI_PTR scalar(XrSession, const XrActionStateGetInfo* in, XrActionStateFloat* out) {
    const auto& a = actions[id(in->action)];
    require(a.type == XR_ACTION_TYPE_FLOAT_INPUT, "query scalar type");
    out->isActive = a.active; out->currentState = a.x; return XR_SUCCESS;
}
XrResult XRAPI_PTR vector(XrSession, const XrActionStateGetInfo* in, XrActionStateVector2f* out) {
    const auto& a = actions[id(in->action)];
    require(a.type == XR_ACTION_TYPE_VECTOR2F_INPUT, "query vector type");
    out->isActive = a.active; out->currentState = {a.x, a.y}; return XR_SUCCESS;
}
XrResult XRAPI_PTR profile(XrSession, XrPath, XrInteractionProfileState* out) {
    return stringPath({}, "/interaction_profiles/valve/frame_controller_valve", &out->interactionProfile);
}
XrResult XRAPI_PTR sources(XrSession, const XrBoundSourcesForActionEnumerateInfo* info, uint32_t cap, uint32_t* count, XrPath* out) {
    *count = 1; if (cap) *out = actions[id(info->action)].binding; return XR_SUCCESS;
}
XrResult XRAPI_PTR haptic(XrSession, const XrHapticActionInfo* info, const XrHapticBaseHeader* base) {
    const auto& a = actions[id(info->action)];
    const auto& pulse = *reinterpret_cast<const XrHapticVibration*>(base);
    require(a.name == (pulses % 2 ? "right_haptic" : "left_haptic"), "haptics routed to both output actions");
    require(std::abs(pulse.amplitude - .6f) < 1e-6 && std::abs(pulse.duration - 40000000) < 10,
            "source rumble uses strength and 40 ms pulse");
    ++pulses; return XR_SUCCESS;
}
XrResult XRAPI_PTR stop(XrSession, const XrHapticActionInfo*) { ++stops; return XR_SUCCESS; }
XrResult XRAPI_PTR getProc(XrInstance, const char* name, PFN_xrVoidFunction* out) {
#define FN(n, f) if (!std::strcmp(name, n)) { *out = reinterpret_cast<PFN_xrVoidFunction>(f); return XR_SUCCESS; }
    FN("xrCreateActionSet", createSet) FN("xrDestroyActionSet", destroySet) FN("xrCreateAction", createAction)
    FN("xrStringToPath", stringPath) FN("xrPathToString", pathString) FN("xrSuggestInteractionProfileBindings", suggest)
    FN("xrAttachSessionActionSets", attach) FN("xrSyncActions", sync) FN("xrGetActionStateBoolean", boolean)
    FN("xrGetActionStateFloat", scalar) FN("xrGetActionStateVector2f", vector) FN("xrGetCurrentInteractionProfile", profile)
    FN("xrEnumerateBoundSourcesForAction", sources) FN("xrApplyHapticFeedback", haptic) FN("xrStopHapticFeedback", stop)
#undef FN
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}
Action& action(const char* name) {
    for (auto& a : actions) if (a.name == name) return a;
    std::abort();
}
}
extern "C" int ngb_vr_enabled() { return 1; }
extern "C" int ngb_vr_menu_active() { return menu; }
int main() {
    using namespace ngb::vr;
    require(attachInput(getProc, reinterpret_cast<XrInstance>(1), reinterpret_cast<XrSession>(1)), "production action setup");
    bool recenter = false;
    require(sampleInput(XR_SESSION_STATE_FOCUSED, 1000000000, false, recenter), "initial neutral sample");
    action("a").x = 1; action("right_trigger").x = .5f;
    action("left_stick").x = -1; action("right_stick").y = 1;
    require(sampleInput(XR_SESSION_STATE_FOCUSED, 1100000000, false, recenter), "sample action APIs");
    XBOX_INPUT_STATE pad{};
    require(xbox_InputGetState(0, &pad) == 0 && pad.Gamepad.bAnalogButtons[0] == 255 &&
        pad.Gamepad.bAnalogButtons[7] == 128 && pad.Gamepad.sThumbLX == -32767 && pad.Gamepad.sThumbRY == 32767,
        "XR queries through sampler to game's pad state");
    XBOX_VIBRATION rumble{65535, 10000};
    require(xbox_InputSetState(0, &rumble) == 0, "game rumble call");
    require(sampleInput(XR_SESSION_STATE_FOCUSED, 1200000000, false, recenter) && pulses == 2, "rumble reaches OpenXR outputs");
    sampleInput(XR_SESSION_STATE_VISIBLE, 1300000000, false, recenter);
    require(stops == 2 && xbox_InputGetStateRaw(0, &pad) == 0 && !pad.Gamepad.bAnalogButtons[0] && !pad.Gamepad.sThumbLX,
        "lost focus stops both haptics and clears game input");
    sampleInput(XR_SESSION_STATE_FOCUSED, 1400000000, false, recenter);
    xbox_InputGetState(0, &pad);
    require(!pad.Gamepad.bAnalogButtons[0], "focus gain held action not replayed");
    for (auto& a : actions) a.x = a.y = 0;
    sampleInput(XR_SESSION_STATE_FOCUSED, 1500000000, false, recenter);
    action("a").x = 1;
    sampleInput(XR_SESSION_STATE_FOCUSED, 1600000000, false, recenter);
    xbox_InputGetState(0, &pad);
    require(pad.Gamepad.bAnalogButtons[0] == 255, "neutral rearms production sampler");
    action("a").active = false;
    sampleInput(XR_SESSION_STATE_FOCUSED, 1700000000, false, recenter);
    xbox_InputGetState(0, &pad);
    require(!pad.Gamepad.bAnalogButtons[0], "inactive action ignored even if last value held");
    action("a").active = true;
    require(!sampleInput(XR_SESSION_STATE_FOCUSED, 1800000000, true, recenter), "desk guard rejects physical input before routing");
    xbox_InputGetStateRaw(0, &pad);
    require(!pad.Gamepad.bAnalogButtons[0], "desk guard leaves neutral input");
    destroyInput();
    std::printf("VR action checks: %u passed; 22 bindings, sampler, game pad, XR haptics and desk guard\n", checks);
}
