// SPDX-License-Identifier: MIT
#include "input/gamepad_screen.h"

#include <switch.h>

#include <algorithm>

namespace splatnx::input {

using gfx::CompositeLayout;
using gfx::DkRenderer;

namespace {
constexpr uint32_t kW = DkRenderer::kFbWidth, kH = DkRenderer::kFbHeight;

/// Largest rect with the given aspect ratio inside (w, h), centred.
CompositeLayout::Rect Fit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, float aspect) {
    uint32_t fw = w, fh = uint32_t(float(w) / aspect);
    if (fh > h) {
        fh = h;
        fw = uint32_t(float(h) * aspect);
    }
    return {x + (w - fw) / 2, y + (h - fh) / 2, fw, fh};
}

bool Inside(const CompositeLayout::Rect& r, float x, float y) {
    return x >= float(r.x) && y >= float(r.y) && x < float(r.x + r.w) && y < float(r.y + r.h);
}
} // namespace

CompositeLayout::Rect GamepadScreen::PipRect(uint32_t w, uint32_t h) const {
    const uint32_t margin = 16;
    const uint32_t pw = uint32_t(float(kW) * cfg_.pip_scale);
    const uint32_t ph = pw * h / w;
    const bool right = cfg_.corner == PipCorner::BottomRight || cfg_.corner == PipCorner::TopRight;
    const bool bottom = cfg_.corner == PipCorner::BottomRight || cfg_.corner == PipCorner::BottomLeft;
    return {right ? kW - pw - margin : margin, bottom ? kH - ph - margin : margin, pw, ph};
}

CompositeLayout GamepadScreen::Layout() const {
    CompositeLayout l;
    constexpr float tv_aspect = 16.0f / 9.0f;
    constexpr float drc_aspect = 854.0f / 480.0f;
    switch (Mode()) {
    case ScreenMode::TvOnly:
        l.tv = {0, 0, kW, kH};
        break;
    case ScreenMode::PictureInPicture:
        l.tv = {0, 0, kW, kH};
        l.drc_visible = true;
        l.drc = PipRect(854, 480);
        break;
    case ScreenMode::MapFullscreen:
        l.drc_visible = true;
        l.drc = Fit(0, 0, kW, kH, drc_aspect);
        l.tv = PipRect(1280, 720);
        l.drc_on_top = false;   // TV small, drawn over the map
        break;
    case ScreenMode::SideBySide: {
        const uint32_t tv_w = kW * 2 / 3;
        l.tv = Fit(0, 0, tv_w, kH, tv_aspect);
        l.drc_visible = true;
        l.drc = Fit(tv_w, 0, kW - tv_w, kH, drc_aspect);
        break;
    }
    }
    if (cursor_visible_ && l.drc_visible) {
        l.cursor_visible = true;
        l.cursor_x = l.drc.x + uint32_t(cursor_x_ * float(l.drc.w));
        l.cursor_y = l.drc.y + uint32_t(cursor_y_ * float(l.drc.h));
    }
    return l;
}

bool GamepadScreen::CursorActive(const InputMapper& mapper) const {
    // Docked (or any non-handheld controller): no touch panel available.
    return Mode() == ScreenMode::MapFullscreen && !mapper.Handheld();
}

void GamepadScreen::Update(InputMapper& mapper) {
    // --- Hotkey: tap toggles the map, hold cycles the base mode -------------
    const uint64_t hotkey = mapper.ScreenHotkey();
    if (mapper.SwitchButtons() & hotkey) {
        ++hotkey_frames_;
        if (hotkey_frames_ == cfg_.hold_frames) {
            cfg_.base_mode = ScreenMode((uint8_t(cfg_.base_mode) + 1) % 4);
            if (cfg_.base_mode == ScreenMode::MapFullscreen) cfg_.base_mode = ScreenMode::SideBySide;
            map_open_ = false;
            hold_consumed_ = true;
        }
    } else {
        if (hotkey_frames_ > 0 && !hold_consumed_) map_open_ = !map_open_;
        hotkey_frames_ = 0;
        hold_consumed_ = false;
    }

    // --- Touch routing ------------------------------------------------------
    VpadSample& s = mapper.MutableSample();
    s.touch = {};
    const CompositeLayout layout = Layout();
    cursor_visible_ = CursorActive(mapper);

    if (cursor_visible_) {
        // Virtual cursor: right stick moves, ZR taps. Both are consumed so the
        // game does not aim or shoot while the player picks a jump target.
        const Vec2 rs = s.right_stick;
        cursor_x_ = std::clamp(cursor_x_ + rs.x * cfg_.cursor_speed / float(layout.drc.w), 0.0f, 1.0f);
        cursor_y_ = std::clamp(cursor_y_ - rs.y * cfg_.cursor_speed / float(layout.drc.h), 0.0f, 1.0f);
        s.touch.touched = mapper.SwitchButtons() & HidNpadButton_ZR;
        s.touch.x = cursor_x_;
        s.touch.y = cursor_y_;
        s.right_stick = {0, 0};
        s.hold &= ~(kVpadZR | kVpadRStickUp | kVpadRStickDown | kVpadRStickLeft | kVpadRStickRight);
        return;
    }

    const auto panel = mapper.Panel();
    if (panel.active && layout.drc_visible && Inside(layout.drc, panel.x, panel.y)) {
        s.touch.touched = true;
        s.touch.x = (panel.x - float(layout.drc.x)) / float(layout.drc.w);
        s.touch.y = (panel.y - float(layout.drc.y)) / float(layout.drc.h);
    }
}

} // namespace splatnx::input
