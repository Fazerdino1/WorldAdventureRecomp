#pragma once

#include "memory.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace swa {

struct DolSection {
    bool is_text = false;
    uint32_t index = 0;
    uint32_t file_offset = 0;
    uint32_t vaddr = 0;
    uint32_t size = 0;
};

struct DolInfo {
    uint32_t entry_point = 0;
    uint32_t bss_addr = 0;
    uint32_t bss_size = 0;
    std::vector<DolSection> sections;
};

/// Parses a Nintendo DOL executable and loads its sections + BSS into WiiMemory.
bool load_dol(const std::string& path, WiiMemory& mem, DolInfo& out_info);

}  // namespace swa
