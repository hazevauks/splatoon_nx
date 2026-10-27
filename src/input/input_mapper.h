// SPDX-License-Identifier: MIT
// Switch controllers -> Wii U GamePad (VPAD).
//
// Button mapping is positional (both are Nintendo layouts, so A/B/X/Y match
// by name *and* position). Configurable per button; defaults:
//
//   Switch            Wii U GamePad        notes
//   ----------------  -------------------  ---------------------------------
//   A B X Y           A B X Y
//   L R ZL ZR         L R ZL ZR            ZR = shoot, ZL = squid form
//   L3 R3             StickL StickR
//   + / D-pad         + / D-pad
//   -                 (reserved)           GamePad-screen hotkey (map), see
//                                          gamepad_screen.h; remappable
//   sticks            sticks               deadzone + radial clamp
//   6-axis sensor     gyro / acc / angle   handheld: console IMU,
//                                          Pro Controller: its IMU,
//                                          dual Joy-Con: right Joy-Con
//   touch screen      GamePad touch        via GamepadScreen (rect mapping)
//
// Splatoon aims with the GamePad gyro, so motion quality matters: samples
// are taken every frame and the angle is integrated by the HID service; the
// axis remap below (kDefaultAxisMap) is the part most likely to need tuning
// on hardware.
#pragma once

#include "input/vpad_types.h"

#include <array>
#include <cstdint>

namespace splatnx::input {

struct AxisMap {
    // For each VPAD axis (x, y, z): which Switch axis (0..2) and its sign.
    std::array<uint8_t, 3> source{0, 2, 1};
    std::array<float, 3> sign{1.0f, 1.0f, -1.0f};
};

struct InputConfig {
    float stick_deadzone = 0.12f;
    float gyro_scale = 1.0f;
    AxisMap axes{};
    bool invert_gyro_y = false;
    uint64_t screen_hotkey = 0;   // HidNpadButton mask; 0 = default (Minus)
};

class InputMapper {
public:
    bool Init(const InputConfig& config);
    /// Poll HID once (call once per frame from the main/present thread).
    void Update();

    [[nodiscard]] const VpadSample& Sample() const { return sample_; }
    VpadSample& MutableSample() { return sample_; }

    /// Raw Switch button state, before mapping (for runtime hotkeys).
    [[nodiscard]] uint64_t SwitchButtons() const { return buttons_; }
    [[nodiscard]] uint64_t SwitchButtonsDown() const { return buttons_down_; }
    [[nodiscard]] bool Handheld() const { return handheld_; }
    [[nodiscard]] uint64_t ScreenHotkey() const;

    /// Touch on the Switch panel in 1280x720 pixels (handheld only).
    struct PanelTouch {
        bool active = false;
        float x = 0, y = 0;
    };
    [[nodiscard]] PanelTouch Panel() const { return panel_; }

private:
    void UpdateMotion();

    InputConfig config_{};
    VpadSample sample_{};
    uint64_t buttons_ = 0, buttons_down_ = 0;
    bool handheld_ = false;
    PanelTouch panel_{};
    void* pad_ = nullptr;   // PadState (kept opaque to avoid <switch.h> in headers)
    uint32_t six_axis_[3] = {};
    bool six_axis_started_ = false;
    uint32_t style_ = 0;
};

} // namespace splatnx::input
