// SPDX-License-Identifier: MIT
// Wii U GamePad (VPAD) data as the game reads it, plus the host-side sample.
#pragma once

#include "common/bswap.h"

#include <cstddef>
#include <cstdint>

namespace splatnx::input {

// VPADButtons
enum VpadButton : uint32_t {
    kVpadSync = 0x00000001, kVpadHome = 0x00000002, kVpadMinus = 0x00000004, kVpadPlus = 0x00000008,
    kVpadR = 0x00000010, kVpadL = 0x00000020, kVpadZR = 0x00000040, kVpadZL = 0x00000080,
    kVpadDown = 0x00000100, kVpadUp = 0x00000200, kVpadRight = 0x00000400, kVpadLeft = 0x00000800,
    kVpadY = 0x00001000, kVpadX = 0x00002000, kVpadB = 0x00004000, kVpadA = 0x00008000,
    kVpadTV = 0x00010000, kVpadStickR = 0x00020000, kVpadStickL = 0x00040000,
    kVpadRStickDown = 0x00800000, kVpadRStickUp = 0x01000000, kVpadRStickRight = 0x02000000,
    kVpadRStickLeft = 0x04000000, kVpadLStickDown = 0x08000000, kVpadLStickUp = 0x10000000,
    kVpadLStickRight = 0x20000000, kVpadLStickLeft = 0x40000000,
};

struct Vec2 { float x, y; };
struct Vec3 { float x, y, z; };

/// Host-endian sample produced by the InputMapper every frame.
struct VpadSample {
    uint32_t hold = 0;
    Vec2 left_stick{}, right_stick{};        // -1..1, +y = up
    Vec3 acc{0, -1, 0};                      // in g
    Vec3 gyro{};                             // revolutions per second
    Vec3 angle{};                            // accumulated revolutions
    Vec3 dir_x{1, 0, 0}, dir_y{0, 1, 0}, dir_z{0, 0, 1};   // orientation basis
    struct Touch {
        bool touched = false;
        float x = 0, y = 0;                  // normalised 0..1 over the GamePad screen, top-left origin
    } touch;
};

// --- Guest layout (big-endian) -------------------------------------------------
struct VPADVec2 { be<float> x, y; };
struct VPADVec3 { be<float> x, y, z; };

struct VPADTouchData {                  // 0x08
    be<uint16_t> x;
    be<uint16_t> y;
    be<uint16_t> touched;
    be<uint16_t> validity;              // 0 = valid
};

struct VPADStatus {                     // 0xAC
    be<uint32_t> hold;                  // 0x00
    be<uint32_t> trigger;               // 0x04
    be<uint32_t> release;               // 0x08
    VPADVec2 left_stick;                // 0x0C
    VPADVec2 right_stick;               // 0x14
    VPADVec3 acc;                       // 0x1C
    be<float> acc_magnitude;            // 0x28
    be<float> acc_variation;            // 0x2C
    VPADVec2 acc_vertical;              // 0x30
    VPADVec3 gyro;                      // 0x38
    VPADVec3 angle;                     // 0x44
    int8_t error;                       // 0x50
    uint8_t _pad0;
    VPADTouchData tp_normal;            // 0x52
    VPADTouchData tp_filtered1;         // 0x5A
    VPADTouchData tp_filtered2;         // 0x62
    uint8_t _pad1[2];                   // 0x6A
    VPADVec3 dir_x, dir_y, dir_z;       // 0x6C
    be<uint32_t> using_headphones;      // 0x90
    VPADVec3 mag;                       // 0x94
    uint8_t slide_volume;               // 0xA0
    uint8_t battery;                    // 0xA1
    uint8_t mic_status;                 // 0xA2
    uint8_t slide_volume_ex;            // 0xA3
    uint8_t _pad2[8];                   // 0xA4
};
static_assert(offsetof(VPADStatus, gyro) == 0x38);
static_assert(offsetof(VPADStatus, tp_normal) == 0x52);
static_assert(offsetof(VPADStatus, dir_x) == 0x6C);
static_assert(offsetof(VPADStatus, slide_volume) == 0xA0);
static_assert(sizeof(VPADStatus) == 0xAC);

// Raw touch-panel space we emit, and its inverse in VPADGetTPCalibratedPoint.
// The calibrated space is 1280x720 regardless of the DRC's 854x480 panel.
inline constexpr float kTpRawMin = 100.0f, kTpRawRange = 3900.0f;
inline constexpr float kTpCalibratedW = 1280.0f, kTpCalibratedH = 720.0f;

} // namespace splatnx::input
