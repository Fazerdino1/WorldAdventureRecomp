#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace swa {

/// Parses Wii fst.bin to map DVD entrynums and paths to extracted/DATA/files/.
class DvdFst {
public:
    bool load(const std::string& data_dir);

    int32_t path_to_entrynum(const std::string& path, int32_t current_dir = 0) const;
    std::string entrynum_to_host_path(int32_t entrynum) const;
    size_t entry_count() const { return entries_.size(); }
    const std::vector<uint8_t>& raw_bytes() const { return raw_fst_; }

private:
    struct Entry {
        bool is_dir = false;
        std::string full_path;
        uint32_t size = 0;
    };
    std::string files_dir_;
    std::vector<uint8_t> raw_fst_;
    std::vector<Entry> entries_;
    std::unordered_map<std::string, int32_t> path_map_;
};

}  // namespace swa
