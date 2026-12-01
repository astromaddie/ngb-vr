#include "vr/controller.h"
#include "vr/recenter.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

static unsigned checks, remaps;
static bool enabled = true;
static bool delayed_press = false;
static void require(bool condition, const char* message) {
    ++checks;
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
extern "C" int ngb_vr_enabled() { return enabled; }
extern "C" void xbox_pad_remap(XBOX_INPUT_STATE* state, DWORD) {
    ++remaps;
    // A deliberately rebound button proves the external source reaches the
    // same remapper, while raw consumers still see the physical layout.
    state->Gamepad.bAnalogButtons[2] = state->Gamepad.bAnalogButtons[0];
    state->Gamepad.bAnalogButtons[0] = 0;
    if (delayed_press) state->Gamepad.bAnalogButtons[1] = 255;
}
using namespace ngb::vr;
int main() {
    xbox_InputInit();
    Controller controller;
    ActionState state{};
    state.focused = true;
    controller.update(state, 0);
    require(controller.armed(), "neutral initial sample arms");
    const unsigned expectedAnalog[] = {0, 1, 2, 3, 4, 5};
    for (unsigned b = 0; b < 6; ++b) {
        state.buttons = 1u << b;
        auto result = controller.update(state, .1);
        for (unsigned a = 0; a < 8; ++a)
            require(result.pad.bAnalogButtons[a] == (a == expectedAnalog[b] ? 255 : 0), "physical face/bumper identity");
    }
    const unsigned button[] = {Up, Down, Left, Right, Menu, LeftClick, RightClick};
    const unsigned expected[] = {1, 2, 4, 8, 16, 64, 128};
    for (unsigned n = 0; n < 7; ++n) {
        state.buttons = 1u << button[n];
        require(controller.update(state, .2).pad.wButtons == expected[n], "native D-pad/Menu/click map");
    }
    state.buttons = 0;
    state.leftTrigger = .5; state.rightTrigger = 1;
    state.leftStick = {-1, 1}; state.rightStick = {.5, -.5};
    auto result = controller.update(state, .3);
    require(result.pad.bAnalogButtons[6] == 128 && result.pad.bAnalogButtons[7] == 255, "analog triggers");
    require(result.pad.sThumbLX == -32767 && result.pad.sThumbLY == 32767 &&
            result.pad.sThumbRX == 16384 && result.pad.sThumbRY == -16384, "both stick axes and signs");
    state = {}; state.focused = true;
    controller.update(state, 1);
    state.buttons = 1u << ViewButton;
    require(controller.update(state, 2).pad.wButtons == 0, "View press held before dispatch");
    state.buttons = 0;
    require(controller.update(state, 2.2).pad.wButtons == 32, "short View is Back");
    require(controller.update(state, 2.25).pad.wButtons == 32, "Back survives a game poll interval");
    require(controller.update(state, 2.3).pad.wButtons == 0, "Back pulse expires");
    state.buttons = 1u << ViewButton;
    controller.update(state, 3);
    require(!controller.update(state, 3.999).recenter, "recentre not early");
    result = controller.update(state, 4);
    require(result.recenter && result.pad.wButtons == 0, "one second recentre consumed");
    require(!controller.update(state, 4.1).recenter, "recentre once per press");
    state.buttons = 0;
    require(controller.update(state, 4.2).pad.wButtons == 0, "hold release never Back");
    state.buttons = 1u << ViewButton; controller.update(state, 5);
    state.buttons = 0;
    require(controller.update(state, 6.2).recenter, "late release still a hold");
    for (bool viewFirst : {false, true}) for (bool releaseViewFirst : {false, true}) {
        controller.reset(); state.buttons = 0; controller.update(state, 10);
        state.buttons = 1u << (viewFirst ? ViewButton : Menu); controller.update(state, 11);
        state.buttons |= (1u << ViewButton) | (1u << Menu);
        result = controller.update(state, 12.5);
        require(!result.recenter && result.pad.wButtons == 16, "Menu wins over system hold");
        state.buttons = 1u << (releaseViewFirst ? Menu : ViewButton);
        result = controller.update(state, 13);
        require(!result.recenter && result.pad.wButtons == (releaseViewFirst ? 16 : 0),
                "neither chord release order dispatches View");
        state.buttons = 0;
        require(controller.update(state, 13.1).pad.wButtons == 0, "no queued Back after chord");
    }
    state.buttons = 1u << ViewButton; controller.update(state, 14, true);
    state.buttons = 0;
    result = controller.update(state, 14.2, true);
    require(result.pad.bAnalogButtons[1] == 255 && !result.pad.wButtons, "View navigates back in menus");
    state.buttons = (1u << A) | (1u << ViewButton);
    state.leftStick = {1, 0}; state.rightTrigger = 1;
    controller.update(state, 15);
    state.focused = false;
    result = controller.update(state, 16);
    require(!result.pad.wButtons && !result.pad.bAnalogButtons[0] && !result.pad.sThumbLX, "focus loss neutralizes pad");
    state.focused = true;
    require(!controller.update(state, 20).recenter && !controller.armed(), "held inputs cannot rearm after focus gain");
    state.buttons = 0;
    controller.update(state, 21);
    require(!controller.armed(), "held stick/trigger also prevent rearming");
    state = {}; state.focused = true;
    controller.update(state, 22);
    require(controller.armed(), "neutral sample rearms");
    state.buttons = 1u << A;
    result = controller.update(state, 23);
    require(result.pad.bAnalogButtons[0] == 255, "new press reaches pad after rearm");

    // The actual runtime input entry points, with no SDL init/controller.
    publishInput(result, true, true);
    require(xbox_InputControllerPresent() && xbox_InputIsConnected(0) && !xbox_InputIsConnected(1), "XR port enumeration without SDL");
    require(!xbox_InputKeyboardActive(), "XR owns prompts and ignores SDL keyboard");
    XBOX_INPUT_STATE pad{};
    require(xbox_InputGetStateRaw(0, &pad) == 0 && pad.Gamepad.bAnalogButtons[0] == 255 && remaps == 0, "raw production route");
    require(xbox_InputGetState(0, &pad) == 0 && pad.Gamepad.bAnalogButtons[0] == 0 &&
            pad.Gamepad.bAnalogButtons[2] == 255 && remaps == 1, "guest production route invokes remapper once");
    require(xbox_InputGetState(1, &pad) != 0, "XR only owns first port");
    XBOX_INPUT_CAPABILITIES caps{};
    require(xbox_InputGetCapabilities(0, 0, &caps) == 0 && caps.Vibration.wLeftMotorSpeed == 65535, "rumble capabilities without SDL");
    XBOX_VIBRATION rumble{10000, 32768};
    require(xbox_InputSetState(0, &rumble) == 0, "production rumble route without SDL");
    sfvr_haptic_queue queue{}; takeHaptics(queue);
    require(std::abs(queue.amplitude[0] - 32768.f/65535) < 1e-6 && queue.amplitude[0] == queue.amplitude[1] &&
            queue.seconds[0] == .04f, "dual-band max on both hands at 40 ms");
    result = {}; result.recenter = true; publishInput(result, true, true);
    takeHaptics(queue);
    require(queue.amplitude[0] == .6f && queue.amplitude[1] == .6f && queue.seconds[0] == .08f, "system buzz on both hands");
    clearInput(); xbox_InputSetState(0, &rumble); takeHaptics(queue);
    require(queue.amplitude[0] == 0 && queue.amplitude[1] == 0, "focus loss drops rumble");
    require(xbox_InputGetStateRaw(0, &pad) == 0 && !pad.Gamepad.bAnalogButtons[0], "owned neutral prevents SDL fallback");
    delayed_press = true;
    xbox_InputGetState(0, &pad);
    require(!pad.Gamepad.bAnalogButtons[1], "focus loss blocks a delayed remapper press");
    delayed_press = false;
    state.leftTrigger = std::numeric_limits<float>::quiet_NaN();
    state.leftStick = {2, -2};
    result = controller.update(state, 24);
    require(result.pad.bAnalogButtons[6] == 0 && result.pad.sThumbLX == 32767 && result.pad.sThumbLY == -32767, "bounded axes and invalid float");

    Pose anchor; anchor.positionMeters = {1, 1.6f, 2};
    LocatedViews views;
    for (auto& eye : views.eyes) { eye.pose.positionMeters = {3, 1.8f, 4}; eye.pose.orientation = {0, .70710678f, 0, .70710678f}; }
    const auto offset = recenteredSpace({}, anchor, views);
    require(std::abs(offset.positionMeters[0] - 1) < 1e-5 && std::abs(offset.positionMeters[2] - 5) < 1e-5 &&
            offset.positionMeters[1] == 0, "recentre horizontal origin without changing height");
    views.eyes[0].pose = views.eyes[1].pose = anchor;
    const auto again = recenteredSpace(offset, anchor, views);
    require(std::abs(again.positionMeters[0] - offset.positionMeters[0]) < 1e-5 &&
            std::abs(again.orientation[1] - offset.orientation[1]) < 1e-5, "repeated recentre composes without drift");
    enabled = false;
    require(!ngb_vr_input_owned() && !xbox_InputControllerPresent(), "runtime VR off returns to existing SDL path");
    std::printf("VR input checks: %u passed; production raw, remap, focus, haptics, recentre\n", checks);
}
