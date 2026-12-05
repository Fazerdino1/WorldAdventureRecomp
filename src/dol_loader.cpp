#include "dol_loader.hpp"

#include <fstream>
#include <iostream>

namespace swa {

namespace {
uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
}  // namespace

bool load_dol(const std::string& path, WiiMemory& mem, DolInfo& out_info) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        std::cerr << "Failed to open DOL: " << path << "\n";
        return false;
    }
    const auto file_size = static_cast<size_t>(file.tellg());
    if (file_size < 0x100) {
        std::cerr << "DOL file too small: " << path << "\n";
        return false;
    }
    file.seekg(0);
    std::vector<uint8_t> raw(file_size);
    if (!file.read(reinterpret_cast<char*>(raw.data()), file_size)) {
        std::cerr << "Failed to read DOL: " << path << "\n";
        return false;
    }

    out_info = DolInfo{};
    out_info.bss_addr = be32(&raw[0xD8]);
    out_info.bss_size = be32(&raw[0xDC]);
    out_info.entry_point = be32(&raw[0xE0]);

    // The BSS range spans .sdata/.sdata2 (DATA6/7), so it must be cleared before sections are mapped
    if (out_info.bss_size > 0 && !mem.zero_bytes(out_info.bss_addr, out_info.bss_size)) {
        std::cerr << "Failed to zero BSS\n";
        return false;
    }

    for (uint32_t i = 0; i < 7; ++i) {
        uint32_t foff = be32(&raw[0x00 + i * 4]);
        uint32_t vaddr = be32(&raw[0x48 + i * 4]);
        uint32_t size = be32(&raw[0x90 + i * 4]);
        if (size == 0) continue;
        if (foff + size > file_size || !mem.write_bytes(vaddr, raw.data() + foff, size)) {
            std::cerr << "Failed to map TEXT" << i << "\n";
            return false;
        }
        out_info.sections.push_back({true, i, foff, vaddr, size});
    }

    for (uint32_t i = 0; i < 11; ++i) {
        uint32_t foff = be32(&raw[0x1C + i * 4]);
        uint32_t vaddr = be32(&raw[0x64 + i * 4]);
        uint32_t size = be32(&raw[0xAC + i * 4]);
        if (size == 0) continue;
        if (foff + size > file_size || !mem.write_bytes(vaddr, raw.data() + foff, size)) {
            std::cerr << "Failed to map DATA" << i << "\n";
            return false;
        }
        out_info.sections.push_back({false, i, foff, vaddr, size});
    }

    return true;
}

}  // namespace swa
