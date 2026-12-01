#pragma once
#include "vr/input.h"
#include "sfvr/sfvr_view.h"
#include "sfvr/sfvr_haptics.h"
#include <array>
#include <cstdint>

namespace ngb::vr {
enum Button { A, B, X, Y, LeftBumper, RightBumper, Up, Down, Left, Right,
              Menu, ViewButton, LeftClick, RightClick, ButtonCount };
struct ActionState {
    uint32_t buttons = 0;
    float leftTrigger = 0, rightTrigger = 0;
    std::array<float, 2> leftStick{}, rightStick{};
    float leftGrip = 0, rightGrip = 0;
    bool focused = false;
};
struct ControllerResult {
    XBOX_GAMEPAD pad{};
    bool recenter = false;
};
class Controller {
public:
    ControllerResult update(const ActionState&, double seconds, bool menu = false);
    void reset();
    bool armed() const { return armed_; }
private:
    bool armed_ = false, menu_blocked_ = false;
    sfvr_view_button view_{};
    double back_until_ = 0;
};
bool anyInput(const ActionState&);
void publishInput(const ControllerResult&, bool focused, bool armed);
void clearInput();
void takeHaptics(sfvr_haptic_queue&);
}
