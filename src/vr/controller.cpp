#include "vr/controller.h"
#include "vr/lifecycle.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace ngb::vr {
namespace {
float finiteClamp(float x, float low, float high) {
    return std::isfinite(x) ? std::clamp(x, low, high) : 0;
}
short axis(float x) { return short(std::lround(finiteClamp(x, -1, 1) * 32767)); }
unsigned char trigger(float x) { return (unsigned char)std::lround(finiteClamp(x, 0, 1) * 255); }
std::mutex input_mutex;
XBOX_INPUT_STATE snapshot{};
bool accepting_rumble = false;
sfvr_haptic_queue haptics{};
}
bool anyInput(const ActionState& s) {
    return s.buttons || s.leftTrigger > .1f || s.rightTrigger > .1f ||
        s.leftGrip > .2f || s.rightGrip > .2f ||
        std::abs(s.leftStick[0]) > .2f || std::abs(s.leftStick[1]) > .2f ||
        std::abs(s.rightStick[0]) > .2f || std::abs(s.rightStick[1]) > .2f;
}
void Controller::reset() {
    armed_ = false;
    menu_blocked_ = false;
    back_until_ = 0;
    sfvr_view_reset(&view_);
}
ControllerResult Controller::update(const ActionState& s, double seconds, bool menu) {
    ControllerResult result;
    if (!s.focused || !std::isfinite(seconds)) { reset(); return result; }
    if (!armed_) {
        if (anyInput(s)) return result;
        armed_ = true;
        sfvr_view_update(&view_, nullptr, 0, seconds);
        return result;
    }
    auto down = [&](Button b) { return (s.buttons & (1u << b)) != 0; };
    auto& pad = result.pad;
    const Button analog[] = { A, B, X, Y, LeftBumper, RightBumper };
    for (unsigned i = 0; i < 6; ++i) pad.bAnalogButtons[i] = down(analog[i]) ? 255 : 0;
    pad.bAnalogButtons[XBOX_BUTTON_LTRIGGER] = trigger(s.leftTrigger);
    pad.bAnalogButtons[XBOX_BUTTON_RTRIGGER] = trigger(s.rightTrigger);
    const Button digital[] = { Up, Down, Left, Right, Menu, ViewButton, LeftClick, RightClick };
    for (unsigned i = 0; i < 8; ++i)
        if (i != 5 && down(digital[i])) pad.wButtons |= 1u << i;
    pad.sThumbLX = axis(s.leftStick[0]);
    pad.sThumbLY = axis(s.leftStick[1]); // XR and Xbox both point up.
    pad.sThumbRX = axis(s.rightStick[0]);
    pad.sThumbRY = axis(s.rightStick[1]);

    // Menu wins over View, including either release order. Never deliver the
    // game's Start+Back reset or a delayed Back after closing its pause menu.
    if (down(Menu)) {
        menu_blocked_ = true;
        back_until_ = 0;
        sfvr_view_reset(&view_);
    }
    if (menu_blocked_) {
        if (!down(Menu) && !down(ViewButton)) {
            menu_blocked_ = false;
            sfvr_view_update(&view_, nullptr, 0, seconds);
        }
    } else {
        const unsigned event = sfvr_view_update(&view_, nullptr, down(ViewButton), seconds);
        result.recenter = (event & SFVR_VIEW_RECENTRE) != 0;
        if (event & SFVR_VIEW_SHORT_PRESS) back_until_ = seconds + .09;
        if (seconds < back_until_) {
            if (menu) pad.bAnalogButtons[XBOX_BUTTON_B] = 255;
            else pad.wButtons |= XBOX_GAMEPAD_BACK;
        }
    }
    return result;
}
void publishInput(const ControllerResult& result, bool focused, bool armed) {
    std::lock_guard lock(input_mutex);
    if (std::memcmp(&snapshot.Gamepad, &result.pad, sizeof result.pad)) ++snapshot.dwPacketNumber;
    snapshot.Gamepad = result.pad;
    accepting_rumble = focused && armed;
    if (!accepting_rumble) sfvr_haptic_queue_clear(&haptics);
    if (result.recenter) sfvr_haptic_event(&haptics, SFVR_HAND_BOTH, SFVR_HAPTIC_SYSTEM);
}
void clearInput() { publishInput({}, false, false); }
void takeHaptics(sfvr_haptic_queue& out) {
    std::lock_guard lock(input_mutex);
    out = haptics;
    sfvr_haptic_queue_clear(&haptics);
}
}
extern "C" int ngb_vr_input_owned() { return ngb_vr_enabled(); }
extern "C" int ngb_vr_input_read(XBOX_INPUT_STATE* state) {
    std::lock_guard lock(ngb::vr::input_mutex);
    *state = ngb::vr::snapshot;
    return ngb::vr::accepting_rumble;
}
extern "C" void ngb_vr_input_rumble(const XBOX_VIBRATION* vibration) {
    std::lock_guard lock(ngb::vr::input_mutex);
    if (ngb::vr::accepting_rumble)
        sfvr_haptic_rumble(&ngb::vr::haptics, SFVR_HAND_BOTH,
                          vibration->wLeftMotorSpeed, vibration->wRightMotorSpeed);
}
extern "C" void ngb_vr_input_observe(const XBOX_INPUT_STATE* state, int raw) {
    if (!std::getenv("NGB_VR_INPUT_SCRIPT")) return;
    static std::mutex log_mutex;
    static XBOX_INPUT_STATE last[2]{};
    std::lock_guard lock(log_mutex);
    const auto& p = state->Gamepad;
    if (!std::memcmp(&last[!!raw].Gamepad, &p, sizeof p)) return;
    last[!!raw] = *state;
    // t_us (monotonic) lets a scripted run compare when the game read each change.
    const long long t_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr, "[xr-pad] %s packet=%u buttons=%04x analog=%u,%u,%u,%u,%u,%u,%u,%u sticks=%d,%d,%d,%d t_us=%lld\n",
        raw ? "raw" : "game", state->dwPacketNumber, p.wButtons,
        p.bAnalogButtons[0], p.bAnalogButtons[1], p.bAnalogButtons[2], p.bAnalogButtons[3],
        p.bAnalogButtons[4], p.bAnalogButtons[5], p.bAnalogButtons[6], p.bAnalogButtons[7],
        p.sThumbLX, p.sThumbLY, p.sThumbRX, p.sThumbRY, t_us);
}
