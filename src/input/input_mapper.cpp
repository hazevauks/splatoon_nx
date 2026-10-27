// SPDX-License-Identifier: MIT
#include "input/input_mapper.h"

#include "common/log.h"

#include <switch.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace splatnx::input {

namespace {

struct ButtonMap {
    uint64_t nx;
    uint32_t vpad;
};

// Minus is deliberately absent: it is the GamePad-screen hotkey by default.
constexpr ButtonMap kButtons[] = {
    {HidNpadButton_A, kVpadA},       {HidNpadButton_B, kVpadB},         {HidNpadButton_X, kVpadX},
    {HidNpadButton_Y, kVpadY},       {HidNpadButton_L, kVpadL},         {HidNpadButton_R, kVpadR},
    {HidNpadButton_ZL, kVpadZL},     {HidNpadButton_ZR, kVpadZR},       {HidNpadButton_Plus, kVpadPlus},
    {HidNpadButton_StickL, kVpadStickL}, {HidNpadButton_StickR, kVpadStickR},
    {HidNpadButton_Up, kVpadUp},     {HidNpadButton_Down, kVpadDown},   {HidNpadButton_Left, kVpadLeft},
    {HidNpadButton_Right, kVpadRight},
};

Vec2 Stick(HidAnalogStickState s, float deadzone) {
    float x = float(s.x) / float(JOYSTICK_MAX), y = float(s.y) / float(JOYSTICK_MAX);
    const float mag = std::sqrt(x * x + y * y);
    if (mag < deadzone) return {0, 0};
    // Rescale so the output starts at 0 just outside the deadzone and clamp
    // to the unit circle (the GamePad sticks report a circular range).
    const float scaled = std::min(1.0f, (mag - deadzone) / (1.0f - deadzone));
    return {x / mag * scaled, y / mag * scaled};
}

uint32_t StickDirections(Vec2 l, Vec2 r) {
    constexpr float t = 0.5f;
    uint32_t b = 0;
    if (l.x < -t) b |= kVpadLStickLeft;
    if (l.x > t) b |= kVpadLStickRight;
    if (l.y > t) b |= kVpadLStickUp;
    if (l.y < -t) b |= kVpadLStickDown;
    if (r.x < -t) b |= kVpadRStickLeft;
    if (r.x > t) b |= kVpadRStickRight;
    if (r.y > t) b |= kVpadRStickUp;
    if (r.y < -t) b |= kVpadRStickDown;
    return b;
}

Vec3 Remap(const HidVector& v, const AxisMap& m, float scale = 1.0f) {
    const float src[3] = {v.x, v.y, v.z};
    return {src[m.source[0]] * m.sign[0] * scale, src[m.source[1]] * m.sign[1] * scale,
            src[m.source[2]] * m.sign[2] * scale};
}

} // namespace

bool InputMapper::Init(const InputConfig& config) {
    config_ = config;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    auto* pad = new PadState();
    padInitializeDefault(pad);
    pad_ = pad;
    hidInitializeTouchScreen();
    return true;
}

uint64_t InputMapper::ScreenHotkey() const {
    return config_.screen_hotkey ? config_.screen_hotkey : uint64_t(HidNpadButton_Minus);
}

void InputMapper::UpdateMotion() {
    auto* pad = static_cast<PadState*>(pad_);
    const uint32_t style = padGetStyleSet(pad);

    // (Re)acquire the sensor whenever the controller style changes
    // (docking/undocking, Joy-Con attach, Pro Controller connect).
    if (style != style_ || !six_axis_started_) {
        HidSixAxisSensorHandle handles[2];
        int count = 0;
        if (style & HidNpadStyleTag_NpadHandheld) {
            hidGetSixAxisSensorHandles(&handles[0], 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
            count = 1;
        } else if (style & HidNpadStyleTag_NpadFullKey) {
            hidGetSixAxisSensorHandles(&handles[0], 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey);
            count = 1;
        } else if (style & HidNpadStyleTag_NpadJoyDual) {
            hidGetSixAxisSensorHandles(&handles[0], 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual);
            handles[0] = handles[1];   // aim with the right Joy-Con
            count = 1;
        }
        if (count) {
            hidStartSixAxisSensor(handles[0]);
            static_assert(sizeof(HidSixAxisSensorHandle) <= sizeof(six_axis_));
            std::memcpy(six_axis_, &handles[0], sizeof(HidSixAxisSensorHandle));
            six_axis_started_ = true;
        }
        style_ = style;
        handheld_ = style & HidNpadStyleTag_NpadHandheld;
    }
    if (!six_axis_started_) return;

    HidSixAxisSensorHandle h;
    std::memcpy(&h, six_axis_, sizeof(h));
    HidSixAxisSensorState st{};
    if (hidGetSixAxisSensorStates(h, &st, 1) == 0) return;

    // nn::hid units: acceleration in g, angular velocity and angle in
    // revolutions (1.0 = 360 deg) — the same units VPAD uses.
    const AxisMap& m = config_.axes;
    sample_.acc = Remap(st.acceleration, m);
    sample_.gyro = Remap(st.angular_velocity, m, config_.gyro_scale);
    if (config_.invert_gyro_y) sample_.gyro.y = -sample_.gyro.y;
    sample_.angle = Remap(st.angle, m);
    const HidVector rows[3] = {{st.direction.direction[0][0], st.direction.direction[0][1], st.direction.direction[0][2]},
                               {st.direction.direction[1][0], st.direction.direction[1][1], st.direction.direction[1][2]},
                               {st.direction.direction[2][0], st.direction.direction[2][1], st.direction.direction[2][2]}};
    Vec3 basis[3];
    for (int i = 0; i < 3; ++i) basis[i] = Remap(rows[m.source[i]], m);
    sample_.dir_x = basis[0];
    sample_.dir_y = basis[1];
    sample_.dir_z = basis[2];
}

void InputMapper::Update() {
    auto* pad = static_cast<PadState*>(pad_);
    padUpdate(pad);
    buttons_ = padGetButtons(pad);
    buttons_down_ = padGetButtonsDown(pad);

    uint32_t hold = 0;
    for (const auto& b : kButtons)
        if (buttons_ & b.nx) hold |= b.vpad;
    sample_.left_stick = Stick(padGetStickPos(pad, 0), config_.stick_deadzone);
    sample_.right_stick = Stick(padGetStickPos(pad, 1), config_.stick_deadzone);
    sample_.hold = hold | StickDirections(sample_.left_stick, sample_.right_stick);

    UpdateMotion();

    HidTouchScreenState ts{};
    panel_ = {};
    if (hidGetTouchScreenStates(&ts, 1) && ts.count > 0) {
        panel_.active = true;
        panel_.x = float(ts.touches[0].x);
        panel_.y = float(ts.touches[0].y);
    }
    // sample_.touch is filled by GamepadScreen, which knows where the DRC
    // image is drawn on the panel.
}

} // namespace splatnx::input
