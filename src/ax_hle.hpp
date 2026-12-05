#pragma once

#include "sdk_hle.hpp"

#include <cstdint>
#include <unordered_map>

namespace swa {

/// Stands in for the AX DSP ucode: each audio frame advances and mixes the voice parameter
/// blocks on the host, plays the result through SDL, and signals frame completion to the SDK.
void ax_register_hle(std::unordered_map<uint32_t, RecompFunc>& table);

}  // namespace swa
