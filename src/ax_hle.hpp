#pragma once

#include "sdk_hle.hpp"

#include <cstdint>

namespace swa {

/// Stands in for the AX DSP ucode: each audio frame advances and mixes the voice parameter
/// blocks on the host, plays the result through SDL, and signals frame completion to the SDK.
void ax_register_hle();

}  // namespace swa
