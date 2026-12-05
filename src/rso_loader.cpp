#include "rso_loader.hpp"

#include <fstream>
#include <iostream>

namespace swa {

namespace {
uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

std::string read_cstr(const std::vector<uint8_t>& buf, uint32_t offset) {
    if (offset >= buf.size()) return {};
    const char* start = reinterpret_cast<const char*>(buf.data() + offset);
    size_t max_len = buf.size() - offset;
    size_t len = 0;
    while (len < max_len && start[len] != '\0') ++len;
    return std::string(start, len);
}
}  // namespace

bool load_rso_metadata(const std::string& path, const DolInfo* dol_for_sel, RsoModule& out_mod) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        std::cerr << "Failed to open RSO/SEL: " << path << "\n";
        return false;
    }
    const auto file_size = static_cast<size_t>(file.tellg());
    if (file_size < 0x58) {
        std::cerr << "RSO/SEL too small: " << path << "\n";
        return false;
    }
    file.seekg(0);
    std::vector<uint8_t> raw(file_size);
    if (!file.read(reinterpret_cast<char*>(raw.data()), file_size)) {
        std::cerr << "Failed to read RSO/SEL: " << path << "\n";
        return false;
    }

    out_mod = RsoModule{};
    const uint32_t name_off = be32(&raw[0x10]);
    const uint32_t name_sz = be32(&raw[0x14]);
    out_mod.bss_size = be32(&raw[0x1C]);

    if (name_off + name_sz <= file_size) {
        out_mod.name = read_cstr(raw, name_off);
    }

    const uint32_t int_rel_sz = be32(&raw[0x34]);
    const uint32_t ext_rel_sz = be32(&raw[0x3C]);
    out_mod.internal_relocs = int_rel_sz / 12;
    out_mod.external_relocs = ext_rel_sz / 12;

    const uint32_t exp_off = be32(&raw[0x40]);
    const uint32_t exp_sz = be32(&raw[0x44]);
    const uint32_t exp_str_off = be32(&raw[0x48]);

    const uint32_t imp_off = be32(&raw[0x4C]);
    const uint32_t imp_sz = be32(&raw[0x50]);
    const uint32_t imp_str_off = be32(&raw[0x54]);

    // Build DOL section index -> vaddr map for .sel resolution (1..N -> TEXT..., DATA..., BSS)
    std::unordered_map<uint32_t, uint32_t> dol_sec_vaddr;
    if (dol_for_sel) {
        uint32_t sec_idx = 1;
        for (const auto& s : dol_for_sel->sections) {
            if (s.is_text) dol_sec_vaddr[sec_idx++] = s.vaddr;
        }
        for (const auto& s : dol_for_sel->sections) {
            if (!s.is_text) dol_sec_vaddr[sec_idx++] = s.vaddr;
        }
        dol_sec_vaddr[sec_idx] = dol_for_sel->bss_addr;
    }

    for (uint32_t i = 0; i < exp_sz / 16; ++i) {
        const uint32_t base = exp_off + i * 16;
        if (base + 16 > file_size) break;
        RsoExport e;
        const uint32_t str_rel = be32(&raw[base + 0]);
        e.offset = be32(&raw[base + 4]);
        e.section = be32(&raw[base + 8]);
        e.hash = be32(&raw[base + 12]);
        e.name = read_cstr(raw, exp_str_off + str_rel);
        if (auto it = dol_sec_vaddr.find(e.section); it != dol_sec_vaddr.end()) {
            e.vaddr = it->second + e.offset;
            out_mod.symbol_map[e.name] = e.vaddr;
        }
        out_mod.exports.push_back(std::move(e));
    }

    for (uint32_t i = 0; i < imp_sz / 12; ++i) {
        const uint32_t base = imp_off + i * 12;
        if (base + 12 > file_size) break;
        RsoImport imp;
        const uint32_t str_rel = be32(&raw[base + 0]);
        imp.value = be32(&raw[base + 4]);
        imp.rel_offset = be32(&raw[base + 8]);
        imp.name = read_cstr(raw, imp_str_off + str_rel);
        out_mod.imports.push_back(std::move(imp));
    }

    return true;
}

namespace {
bool apply_ppc_reloc(WiiMemory& mem, uint32_t P, uint32_t type, uint32_t S, uint32_t A) {
    const uint32_t val = S + A;
    switch (type) {
        case 0:  // R_PPC_NONE
            return true;
        case 1:  // R_PPC_ADDR32
            mem.write32(P, val);
            return true;
        case 2: {  // R_PPC_ADDR24
            uint32_t insn = mem.read32(P);
            mem.write32(P, (insn & ~0x03FFFFFCu) | (val & 0x03FFFFFCu));
            return true;
        }
        case 3:  // R_PPC_ADDR16
        case 4:  // R_PPC_ADDR16_LO
            mem.write16(P, uint16_t(val & 0xFFFFu));
            return true;
        case 5:  // R_PPC_ADDR16_HI
            mem.write16(P, uint16_t((val >> 16) & 0xFFFFu));
            return true;
        case 6:  // R_PPC_ADDR16_HA
            mem.write16(P, uint16_t(((val + 0x8000u) >> 16) & 0xFFFFu));
            return true;
        case 10: {  // R_PPC_REL24
            uint32_t insn = mem.read32(P);
            uint32_t diff = val - P;
            mem.write32(P, (insn & ~0x03FFFFFCu) | (diff & 0x03FFFFFCu));
            return true;
        }
        case 11: {  // R_PPC_REL14
            uint32_t insn = mem.read32(P);
            uint32_t diff = val - P;
            mem.write32(P, (insn & ~0x0000FFFCu) | (diff & 0x0000FFFCu));
            return true;
        }
        case 26:  // R_PPC_REL32
            mem.write32(P, val - P);
            return true;
        default:
            return false;
    }
}
}  // namespace

bool load_rso_into_memory(const std::string& path, WiiMemory& mem, uint32_t base_vaddr,
                          const RsoModule& sel, RsoModule& out_mod) {
    if (!load_rso_metadata(path, nullptr, out_mod)) return false;

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto file_size = static_cast<size_t>(file.tellg());
    file.seekg(0);
    std::vector<uint8_t> raw(file_size);
    file.read(reinterpret_cast<char*>(raw.data()), file_size);

    const uint32_t num_sec = be32(&raw[0x08]);
    const uint32_t sec_off = be32(&raw[0x0C]);
    const uint32_t bss_sec = raw[0x23];
    const uint32_t int_rel_off = be32(&raw[0x30]);
    const uint32_t ext_rel_off = be32(&raw[0x38]);

    out_mod.base_vaddr = base_vaddr;
    out_mod.section_vaddrs.assign(num_sec, 0);

    uint32_t cursor = base_vaddr;
    for (uint32_t i = 0; i < num_sec; ++i) {
        const uint32_t foff = be32(&raw[sec_off + i * 8]);
        const uint32_t sz = be32(&raw[sec_off + i * 8 + 4]);
        if (sz == 0) continue;
        cursor = (cursor + 31u) & ~31u;
        out_mod.section_vaddrs[i] = cursor;
        if (i == bss_sec || foff == 0) {
            if (!mem.zero_bytes(cursor, sz)) return false;
        } else if (foff + sz <= file_size) {
            if (!mem.write_bytes(cursor, raw.data() + foff, sz)) return false;
        }
        cursor += sz;
    }
    out_mod.total_mapped_size = cursor - base_vaddr;

    // Resolve export vaddrs
    for (auto& e : out_mod.exports) {
        if (e.section < num_sec && out_mod.section_vaddrs[e.section]) {
            e.vaddr = out_mod.section_vaddrs[e.section] + e.offset;
            out_mod.symbol_map[e.name] = e.vaddr;
        }
    }

    // Apply internal relocations
    for (uint32_t i = 0; i < out_mod.internal_relocs; ++i) {
        const uint32_t base = int_rel_off + i * 12;
        if (base + 12 > file_size) break;
        const uint32_t P = base_vaddr + be32(&raw[base + 0]);
        const uint32_t info = be32(&raw[base + 4]);
        const uint32_t A = be32(&raw[base + 8]);
        const uint32_t type = info & 0xFFu;
        const uint32_t sec = info >> 8;
        if (sec < num_sec && out_mod.section_vaddrs[sec] && mem.translate(P, 4)) {
            if (apply_ppc_reloc(mem, P, type, out_mod.section_vaddrs[sec], A)) {
                ++out_mod.applied_internal;
            }
        }
    }

    // Apply external relocations (resolved against ProjectSWA_R.sel)
    for (uint32_t i = 0; i < out_mod.external_relocs; ++i) {
        const uint32_t base = ext_rel_off + i * 12;
        if (base + 12 > file_size) break;
        const uint32_t P = base_vaddr + be32(&raw[base + 0]);
        const uint32_t info = be32(&raw[base + 4]);
        const uint32_t A = be32(&raw[base + 8]);
        const uint32_t type = info & 0xFFu;
        const uint32_t imp_idx = info >> 8;
        if (imp_idx < out_mod.imports.size() && mem.translate(P, 4)) {
            auto it = sel.symbol_map.find(out_mod.imports[imp_idx].name);
            if (it != sel.symbol_map.end()) {
                if (apply_ppc_reloc(mem, P, type, it->second, A)) {
                    ++out_mod.applied_external;
                }
            }
        }
    }

    return true;
}

}  // namespace swa
