// SPDX-License-Identifier: MIT
// Shim for Cemu's ActiveSettings: the offline translator's fixed choices.
#pragma once
class ActiveSettings {
public:
    static bool DumpShadersEnabled() { return false; }
    static bool ShaderPreventInfiniteLoopsEnabled() { return false; }
    static bool ForceSamplerRoundToPrecision() { return false; }
};
