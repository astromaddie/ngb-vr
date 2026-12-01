#define XR_NO_PROTOTYPES
#include "vr/openxr_input.h"
#include "vr/controller.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" int ngb_vr_menu_active();
namespace ngb::vr {
namespace {
struct Binding { const char* name; XrActionType type; const char* path; };
// Button order is the public ActionState order. Frame ABXY all live on the right.
constexpr Binding bindings[] = {
    {"a", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/a/click"},
    {"b", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/b/click"},
    {"x", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/x/click"},
    {"y", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/y/click"},
    {"left_bumper", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/bumper/click"},
    {"right_bumper", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/bumper/click"},
    {"up", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/dpad_up/click"},
    {"down", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/dpad_down/click"},
    {"left", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/dpad_left/click"},
    {"right", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/dpad_right/click"},
    {"menu", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/menu/click"},
    {"view", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/view/click"},
    {"left_click", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/thumbstick/click"},
    {"right_click", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/thumbstick/click"},
    {"left_trigger", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/left/input/trigger/value"},
    {"right_trigger", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/trigger/value"},
    {"left_stick", XR_ACTION_TYPE_VECTOR2F_INPUT, "/user/hand/left/input/thumbstick"},
    {"right_stick", XR_ACTION_TYPE_VECTOR2F_INPUT, "/user/hand/right/input/thumbstick"},
    {"left_grip", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/left/input/squeeze/value"},
    {"right_grip", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/squeeze/value"},
    {"left_haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, "/user/hand/left/output/haptic"},
    {"right_haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, "/user/hand/right/output/haptic"}
};
struct Api {
    PFN_xrCreateActionSet createActionSet{};
    PFN_xrDestroyActionSet destroyActionSet{};
    PFN_xrCreateAction createAction{};
    PFN_xrStringToPath stringToPath{};
    PFN_xrPathToString pathToString{};
    PFN_xrSuggestInteractionProfileBindings suggest{};
    PFN_xrAttachSessionActionSets attach{};
    PFN_xrSyncActions sync{};
    PFN_xrGetActionStateBoolean boolean{};
    PFN_xrGetActionStateFloat scalar{};
    PFN_xrGetActionStateVector2f vector{};
    PFN_xrGetCurrentInteractionProfile profile{};
    PFN_xrEnumerateBoundSourcesForAction sources{};
    PFN_xrApplyHapticFeedback haptic{};
    PFN_xrStopHapticFeedback stopHaptic{};
} api;
XrInstance instance{};
XrSession session{};
XrActionSet set{};
std::array<XrAction, std::size(bindings)> actions{};
Controller controller;
bool was_focused = false, logged_sources = false;
float strength = .6f;
bool ok(XrResult result, const char* what) {
    if (XR_FAILED(result)) std::fprintf(stderr, "[xr-input] %s failed result=%d\n", what, result);
    return XR_SUCCEEDED(result);
}
std::string pathName(XrPath path) {
    char text[XR_MAX_PATH_LENGTH]{};
    uint32_t n = 0;
    if (!path || !ok(api.pathToString(instance, path, sizeof text, &n, text), "path name")) return "none";
    return text;
}
struct ScriptLine { double seconds; ActionState state; };
std::vector<ScriptLine> script;
XrTime script_start = 0;
size_t script_line = size_t(-1);
bool loadScript() {
    const char* file = std::getenv("NGB_VR_INPUT_SCRIPT");
    if (!file) return true;
    if (!std::getenv("NGB_VR_DESK")) {
        std::fprintf(stderr, "[xr-input] scripted actions require NGB_VR_DESK\n");
        return false;
    }
    FILE* f = std::fopen(file, "r");
    if (!f) return false;
    char line[512];
    bool valid = true;
    while (std::fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        ScriptLine row{};
        int focus;
        auto& s = row.state;
        if (std::sscanf(line, "%lf %d %x %f %f %f %f %f %f", &row.seconds, &focus,
            &s.buttons, &s.leftTrigger, &s.rightTrigger, &s.leftStick[0], &s.leftStick[1],
            &s.rightStick[0], &s.rightStick[1]) != 9 || !std::isfinite(row.seconds) ||
            row.seconds < 0 || (!script.empty() && row.seconds <= script.back().seconds)) { valid = false; break; }
        s.focused = focus != 0;
        script.push_back(row);
    }
    std::fclose(f);
    std::fprintf(stderr, "[xr-input] diagnostic action samples=%zu valid=%d\n", script.size(), valid);
    return valid && !script.empty();
}
void outputHaptic(int hand, float amplitude, float seconds, void*) {
    XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
    info.action = actions[20 + hand];
    XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};
    vibration.amplitude = amplitude;
    vibration.duration = XrDuration(seconds * 1e9);
    vibration.frequency = XR_FREQUENCY_UNSPECIFIED;
    ok(api.haptic(session, &info, reinterpret_cast<XrHapticBaseHeader*>(&vibration)), "apply haptic");
}
}
bool attachInput(PFN_xrGetInstanceProcAddr get, XrInstance i, XrSession s) {
    instance = i; session = s;
#define LOAD(member, name) if (!ok(get(i, name, reinterpret_cast<PFN_xrVoidFunction*>(&api.member)), name) || !api.member) return false
    LOAD(createActionSet, "xrCreateActionSet"); LOAD(destroyActionSet, "xrDestroyActionSet");
    LOAD(createAction, "xrCreateAction"); LOAD(stringToPath, "xrStringToPath"); LOAD(pathToString, "xrPathToString");
    LOAD(suggest, "xrSuggestInteractionProfileBindings"); LOAD(attach, "xrAttachSessionActionSets");
    LOAD(sync, "xrSyncActions"); LOAD(boolean, "xrGetActionStateBoolean");
    LOAD(scalar, "xrGetActionStateFloat"); LOAD(vector, "xrGetActionStateVector2f");
    LOAD(profile, "xrGetCurrentInteractionProfile"); LOAD(sources, "xrEnumerateBoundSourcesForAction");
    LOAD(haptic, "xrApplyHapticFeedback"); LOAD(stopHaptic, "xrStopHapticFeedback");
#undef LOAD
    XrActionSetCreateInfo info{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(info.actionSetName, "xbox_pad");
    std::strcpy(info.localizedActionSetName, "Xbox Pad");
    if (!ok(api.createActionSet(i, &info, &set), "create set")) return false;
    std::vector<XrActionSuggestedBinding> suggested;
    for (size_t n = 0; n < actions.size(); ++n) {
        XrActionCreateInfo action{XR_TYPE_ACTION_CREATE_INFO};
        action.actionType = bindings[n].type;
        std::strcpy(action.actionName, bindings[n].name);
        std::strcpy(action.localizedActionName, bindings[n].name);
        XrPath path;
        if (!ok(api.createAction(set, &action, &actions[n]), bindings[n].name) ||
            !ok(api.stringToPath(i, bindings[n].path, &path), bindings[n].path)) return false;
        suggested.push_back({actions[n], path});
    }
    XrInteractionProfileSuggestedBinding suggest{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    if (!ok(api.stringToPath(i, "/interaction_profiles/valve/frame_controller_valve", &suggest.interactionProfile), "Frame profile")) return false;
    suggest.countSuggestedBindings = uint32_t(suggested.size());
    suggest.suggestedBindings = suggested.data();
    const XrResult result = api.suggest(i, &suggest);
    std::fprintf(stderr, "[xr-input] Frame profile suggestions=%zu result=%d\n", suggested.size(), result);
    if (!ok(result, "suggest Frame bindings")) return false;
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attach.countActionSets = 1; attach.actionSets = &set;
    if (!ok(api.attach(s, &attach), "attach Xbox action set")) return false;
    if (const char* value = std::getenv("NGB_VR_HAPTICS")) {
        float v = std::strtof(value, nullptr);
        if (std::isfinite(v)) strength = std::fmax(0, std::fmin(1, v));
    }
    std::fprintf(stderr, "[xr-input] Xbox action set attached; port 0 owns input; haptics=%.2f\n", strength);
    return loadScript();
}
void logInputBindings() {
    if (!set) return;
    for (const char* hand : {"/user/hand/left", "/user/hand/right"}) {
        XrPath path;
        XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE};
        if (ok(api.stringToPath(instance, hand, &path), hand) && ok(api.profile(session, path, &state), "active profile"))
            std::fprintf(stderr, "[xr-input] %s profile=%s\n", hand, pathName(state.interactionProfile).c_str());
    }
    unsigned bound = 0;
    for (size_t n = 0; n < actions.size(); ++n) {
        XrBoundSourcesForActionEnumerateInfo info{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO};
        info.action = actions[n];
        uint32_t count = 0;
        if (!ok(api.sources(session, &info, 0, &count, nullptr), "count bound sources")) continue;
        std::vector<XrPath> paths(count);
        if (count && ok(api.sources(session, &info, count, &count, paths.data()), "bound sources")) {
            ++bound;
            for (auto path : paths) std::fprintf(stderr, "[xr-input] bound %s=%s\n", bindings[n].name, pathName(path).c_str());
        }
    }
    logged_sources = true; // Profile-change events request another inventory.
    std::fprintf(stderr, "[xr-input] bound actions=%u/%zu\n", bound, actions.size());
}
void suspendInput() {
    controller.reset();
    clearInput();
    if (set && was_focused) for (unsigned n = 20; n < 22; ++n) {
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO}; info.action = actions[n];
        ok(api.stopHaptic(session, &info), "stop haptic");
    }
    was_focused = false;
}
bool sampleInput(XrSessionState state, XrTime time, bool deskGuard, bool& recenter) {
    if (!set) return false;
    ActionState input{};
    const bool focused = state == XR_SESSION_STATE_FOCUSED;
    if (focused) {
        XrActiveActionSet active{set, XR_NULL_PATH};
        XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO}; sync.countActiveActionSets = 1; sync.activeActionSets = &active;
        const XrResult result = api.sync(session, &sync);
        input.focused = result == XR_SUCCESS;
        if (XR_FAILED(result)) { suspendInput(); return false; }
        for (size_t n = 0; n < 20 && input.focused; ++n) {
            XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO}; get.action = actions[n];
            if (n < ButtonCount) {
                XrActionStateBoolean value{XR_TYPE_ACTION_STATE_BOOLEAN};
                if (!ok(api.boolean(session, &get, &value), bindings[n].name)) { suspendInput(); return false; }
                if (value.isActive && value.currentState) input.buttons |= 1u << n;
            } else if (n == 16 || n == 17) {
                XrActionStateVector2f value{XR_TYPE_ACTION_STATE_VECTOR2F};
                if (!ok(api.vector(session, &get, &value), bindings[n].name)) { suspendInput(); return false; }
                if (value.isActive) (n == 16 ? input.leftStick : input.rightStick) = {value.currentState.x, value.currentState.y};
            } else {
                XrActionStateFloat value{XR_TYPE_ACTION_STATE_FLOAT};
                if (!ok(api.scalar(session, &get, &value), bindings[n].name)) { suspendInput(); return false; }
                if (value.isActive) {
                    float* out = n == 14 ? &input.leftTrigger : n == 15 ? &input.rightTrigger :
                                 n == 18 ? &input.leftGrip : &input.rightGrip;
                    *out = value.currentState;
                }
            }
        }
        if (!was_focused || !logged_sources) logInputBindings();
    }
    if (deskGuard && focused && anyInput(input)) {
        std::fprintf(stderr, "[xr-input] desk check stopped: FOCUSED controller input; wait 20 minutes before retry\n");
        suspendInput();
        return false;
    }
    if (!input.focused && was_focused) suspendInput();
    was_focused = input.focused;
    if (!script.empty() && deskGuard && (state == XR_SESSION_STATE_VISIBLE || focused)) {
        if (!script_start) script_start = time;
        const double elapsed = (time - script_start) / 1e9;
        size_t n = 0;
        while (n + 1 < script.size() && script[n + 1].seconds <= elapsed) ++n;
        input = script[n].state;
        if (n != script_line) {
            script_line = n;
            std::fprintf(stderr, "[xr-input] injected sample=%zu time=%.3f focus=%d buttons=%04x\n", n, elapsed, input.focused, input.buttons);
        }
    }
    const auto mapped = controller.update(input, time / 1e9, ngb_vr_menu_active());
    publishInput(mapped, input.focused, controller.armed());
    recenter |= mapped.recenter;
    sfvr_haptic_queue queue{};
    takeHaptics(queue);
    if (input.focused && script.empty()) sfvr_haptic_flush(&queue, strength, outputHaptic, nullptr);
    return true;
}
void destroyInput() {
    suspendInput();
    if (set) api.destroyActionSet(set);
    set = XR_NULL_HANDLE;
}
}
