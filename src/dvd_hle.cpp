#include "dvd_hle.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>

namespace swa {

namespace {
uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
}  // namespace

bool DvdFst::load(const std::string& data_dir) {
    files_dir_ = data_dir + "/files";
    const std::string fst_path = data_dir + "/sys/fst.bin";
    std::ifstream f(fst_path, std::ios::binary | std::ios::ate);
    if (!f) {
        std::cerr << "[DVD] Failed to open " << fst_path << "\n";
        return false;
    }
    const auto sz = static_cast<size_t>(f.tellg());
    if (sz < 12) return false;
    f.seekg(0);
    std::vector<uint8_t> raw(sz);
    f.read(reinterpret_cast<char*>(raw.data()), sz);

    const uint32_t num_entries = be32(&raw[8]);
    const uint32_t str_table_off = num_entries * 12u;
    if (str_table_off > sz) return false;

    entries_.assign(num_entries, Entry{});
    path_map_.clear();

    // Iterative directory stack: (end_entry_index, dir_prefix)
    std::vector<std::pair<uint32_t, std::string>> dir_stack;
    dir_stack.push_back({num_entries, ""});

    for (uint32_t i = 1; i < num_entries; ++i) {
        while (!dir_stack.empty() && i >= dir_stack.back().first) {
            dir_stack.pop_back();
        }
        const uint8_t* e = &raw[i * 12u];
        const bool is_dir = (e[0] != 0);
        const uint32_t name_off = (uint32_t(e[1]) << 16) | (uint32_t(e[2]) << 8) | uint32_t(e[3]);
        const uint32_t len_or_next = be32(&e[8]);

        std::string name;
        if (str_table_off + name_off < sz) {
            name = reinterpret_cast<const char*>(&raw[str_table_off + name_off]);
        }
        const std::string prefix = dir_stack.empty() ? "" : dir_stack.back().second;
        const std::string full = prefix + "/" + name;

        entries_[i] = Entry{is_dir, full, is_dir ? 0u : len_or_next};
        path_map_[to_lower(full)] = static_cast<int32_t>(i);
        if (is_dir) {
            dir_stack.push_back({len_or_next, full});
        }
    }
    return true;
}

int32_t DvdFst::path_to_entrynum(const std::string& path) const {
    std::string norm = path;
    if (!norm.empty() && norm[0] != '/') norm = "/" + norm;
    auto it = path_map_.find(to_lower(norm));
    return (it != path_map_.end()) ? it->second : -1;
}

std::string DvdFst::entrynum_to_host_path(int32_t entrynum) const {
    if (entrynum <= 0 || static_cast<size_t>(entrynum) >= entries_.size()) return {};
    return files_dir_ + entries_[entrynum].full_path;
}

}  // namespace swa
