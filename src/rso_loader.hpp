#pragma once

#include "dol_loader.hpp"
#include "memory.hpp"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace swa {

struct RsoExport {
    std::string name;
    uint32_t section = 0;
    uint32_t offset = 0;
    uint32_t hash = 0;
    uint32_t vaddr = 0;
};

struct RsoImport {
    std::string name;
    uint32_t value = 0;
    uint32_t rel_offset = 0;
};

struct RsoModule {
    std::string name;
    uint32_t base_vaddr = 0;
    uint32_t total_mapped_size = 0;
    uint32_t bss_size = 0;
    uint32_t internal_relocs = 0;
    uint32_t external_relocs = 0;
    uint32_t applied_internal = 0;
    uint32_t applied_external = 0;
    std::vector<uint32_t> section_vaddrs;
    std::vector<RsoExport> exports;
    std::vector<RsoImport> imports;
    std::unordered_map<std::string, uint32_t> symbol_map;
};

/// Parses a Wii .sel or .rso file and resolves SEL exports against DolInfo.
bool load_rso_metadata(const std::string& path, const DolInfo* dol_for_sel, RsoModule& out_mod);

/// Maps a Wii .rso into WiiMemory at base_vaddr and applies internal + external relocations.
bool load_rso_into_memory(const std::string& path, WiiMemory& mem, uint32_t base_vaddr,
                          const RsoModule& sel, RsoModule& out_mod);

}  // namespace swa
