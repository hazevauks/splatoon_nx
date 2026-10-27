// SPDX-License-Identifier: MIT
// Second-screen (Wii U GamePad / "DRC") handling on a single-screen Switch.
//
// Splatoon draws the battle map — ink coverage, teammates, Super Jump
// targets — on the GamePad. The Switch has one screen, so the DRC image is
// composited with the TV image in one of these modes:
//
//   TvOnly          TV image only. Hotkey *tap* peeks the map full screen.
//   PictureInPicture TV full screen + DRC in a corner (default). Touching the
//                   corner on the handheld panel touches the GamePad.
//   MapFullscreen   DRC full screen, TV small in a corner. Touch maps 1:1;
//                   docked, a virtual cursor (right stick + ZR to tap) stands
//                   in for the touch screen.
//   SideBySide      TV and DRC next to each other (docked on wide TVs).
//
// Hotkey (Minus by default): tap = toggle MapFullscreen <-> previous mode
// (like Splatoon 2's map button), hold 0.5 s = cycle the base mode.
// While MapFullscreen is active on a docked console, the right stick and ZR
// are consumed by the cursor so the game does not also aim/shoot.
#pragma once

#include "gfx/deko/dk_renderer.h"
#include "input/input_mapper.h"

#include <cstdint>

namespace splatnx::input {

enum class ScreenMode : uint8_t { TvOnly, PictureInPicture, MapFullscreen, SideBySide };

enum class PipCorner : uint8_t { BottomRight, BottomLeft, TopRight, TopLeft };

struct ScreenConfig {
    ScreenMode base_mode = ScreenMode::PictureInPicture;
    PipCorner corner = PipCorner::BottomRight;
    float pip_scale = 0.33f;           // fraction of the 1280-px width
    float cursor_speed = 14.0f;        // px per frame at full stick deflection
    uint64_t hold_frames = 30;         // hotkey hold threshold (0.5 s at 60 fps)
};

class GamepadScreen {
public:
    explicit GamepadScreen(const ScreenConfig& cfg = {}) : cfg_(cfg) {}

    /// Per frame, after InputMapper::Update(): handle the hotkey, route the
    /// panel touch / virtual cursor into `mapper.MutableSample().touch`, and
    /// consume inputs the cursor uses.
    void Update(InputMapper& mapper);

    /// Layout for the renderer's compositor (called at present time).
    [[nodiscard]] gfx::CompositeLayout Layout() const;

    [[nodiscard]] ScreenMode Mode() const { return map_open_ ? ScreenMode::MapFullscreen : cfg_.base_mode; }

private:
    [[nodiscard]] gfx::CompositeLayout::Rect PipRect(uint32_t w, uint32_t h) const;
    [[nodiscard]] bool CursorActive(const InputMapper& mapper) const;

    ScreenConfig cfg_;
    bool map_open_ = false;
    uint64_t hotkey_frames_ = 0;
    bool hold_consumed_ = false;
    float cursor_x_ = 0.5f, cursor_y_ = 0.5f;   // normalised over the DRC image
    bool cursor_visible_ = false;
};

} // namespace splatnx::input
