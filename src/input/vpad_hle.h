// SPDX-License-Identifier: MIT
#pragma once

#include "input/vpad_types.h"

namespace splatnx::input {

/// Publish the latest mapped GamePad state; VPADRead (any guest thread)
/// returns it. Called once per frame by the platform loop.
void PublishSample(const VpadSample& sample);

} // namespace splatnx::input
