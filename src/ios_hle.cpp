#include "ios_hle.hpp"

#include "discord_rpc.hpp"
#include "gx_gl.hpp"
#include "logger.hpp"
#include "os_sched.hpp"
#include "sdk_hle.hpp"

#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

namespace swa {

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kIosIpc2 = 0x80435794u;    // __ios_Ipc2(req, cb)
constexpr uint32_t kIosFree = 0x80436EE4u;    // iosFree(heap, ptr)
constexpr uint32_t kIpcHeapAddr = 0x8086E68Cu;  // r13 - 8948: IPC heap handle

enum : uint32_t { kCmdOpen = 1, kCmdClose, kCmdRead, kCmdWrite, kCmdSeek, kCmdIoctl, kCmdIoctlv };

constexpr int32_t IPC_OK = 0, IPC_EINVAL = -4, IPC_ENOENT = -6;
constexpr int32_t FS_EEXIST = -105, FS_ENOENT = -106;
constexpr int32_t DI_SUCCESS = 1;

// Pending (never answered) request marker, e.g. STM event hooks that only reply on power events
constexpr int32_t kNoReply = 0x7FFFFFFF;

uint32_t to_virtual(uint32_t addr) { return addr < 0x80000000u ? addr + 0x80000000u : addr; }

struct Vec {
    uint32_t addr;
    uint32_t len;
};

std::string read_cstr(WiiMemory& mem, uint32_t addr, uint32_t max = 256u) {
    std::string s;
    for (uint32_t i = 0; i < max; ++i) {
        const char c = static_cast<char>(mem.read8(addr + i));
        if (!c) break;
        s.push_back(c);
    }
    return s;
}

void log_once(const std::string& key, const std::string& msg) {
    static std::set<std::string> seen;
    if (seen.insert(key).second) std::cout << "  [IOS] " << msg << "\n";
}

std::string hex(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%X", v);
    return buf;
}

struct Device {
    std::string name;
    virtual ~Device() = default;
    virtual int32_t close() { return IPC_OK; }
    virtual int32_t read(WiiMemory&, uint32_t, uint32_t) { return IPC_EINVAL; }
    virtual int32_t write(WiiMemory&, uint32_t, uint32_t) { return IPC_EINVAL; }
    virtual int32_t seek(int32_t, uint32_t) { return IPC_EINVAL; }
    virtual int32_t ioctl(WiiMemory&, uint32_t cmd, uint32_t, uint32_t, uint32_t, uint32_t) {
        log_once(name + "/ioctl" + hex(cmd), name + ": unhandled ioctl " + hex(cmd));
        return IPC_OK;
    }
    virtual int32_t ioctlv(WiiMemory&, uint32_t cmd, uint32_t, uint32_t, const std::vector<Vec>&) {
        log_once(name + "/ioctlv" + hex(cmd), name + ": unhandled ioctlv " + hex(cmd));
        return IPC_OK;
    }
};

// ---------------------------------------------------------------------------------------------
// /dev/di: the data partition is rebuilt from the extracted files (offsets are in 4-byte units)

class Disc {
public:
    void load(const std::string& data_dir) {
        dir_ = data_dir;
        const std::string sys = data_dir + "/sys/";
        boot_ = slurp(sys + "boot.bin");
        tmd_ = slurp(data_dir + "/tmd.bin");
        if (boot_.size() < 0x440) {
            std::cerr << "[IOS] boot.bin missing\n";
            return;
        }
        const uint64_t dol_off = uint64_t(be32(&boot_[0x420])) << 2;
        const uint64_t fst_off = uint64_t(be32(&boot_[0x424])) << 2;
        add(0, sys + "boot.bin");
        add(0x440, sys + "bi2.bin");
        add(0x2440, sys + "apploader.img");
        add(dol_off, sys + "main.dol");
        add(fst_off, sys + "fst.bin");

        const std::vector<uint8_t> fst = slurp(sys + "fst.bin");
        if (fst.size() < 12) return;
        const uint32_t count = be32(&fst[8]);
        const size_t names = size_t(count) * 12u;
        std::vector<std::pair<uint32_t, std::string>> dirs;  // (end index, prefix)
        for (uint32_t i = 1; i < count && (i + 1) * 12u <= fst.size(); ++i) {
            while (!dirs.empty() && i >= dirs.back().first) dirs.pop_back();
            const uint8_t* e = &fst[i * 12u];
            const bool is_dir = e[0] != 0;
            const uint32_t name_off = be32(e) & 0x00FFFFFFu;
            const std::string name(reinterpret_cast<const char*>(&fst[names + name_off]));
            const std::string full = (dirs.empty() ? std::string() : dirs.back().second) + "/" + name;
            if (is_dir) {
                dirs.push_back({be32(e + 8), full});
            } else {
                Extent ext;
                ext.off = uint64_t(be32(e + 4)) << 2;
                ext.size = be32(e + 8);
                ext.path = data_dir + "/files" + full;
                extents_.push_back(std::move(ext));
            }
        }
        std::sort(extents_.begin(), extents_.end(), [](const Extent& a, const Extent& b) { return a.off < b.off; });
        stage_extents_.clear();
        result_extents_.clear();
        for (size_t idx = 0; idx < extents_.size(); ++idx) {
            Extent& ext = extents_[idx];
            if (const size_t at = ext.path.find("/load_main_game/stage");
                at != std::string::npos && at + 21 < ext.path.size()) {
                ext.sets_werehog = true;
                ext.werehog_val = (ext.path[at + 21] == '1');
                ext.stage_tag = ext.path.substr(at + 16);
                const size_t slash = ext.path.find('/', at + 16);
                if (slash != std::string::npos) {
                    ext.stage_dir = ext.path.substr(at + 16, slash - (at + 16));
                    stage_extents_[ext.stage_dir].push_back(idx);
                }
            } else if (ext.path.find("/ui_world_map") != std::string::npos) {
                ext.sets_werehog = true;
                ext.werehog_val = false;
                ext.stage_tag = "world_map";
            } else if (ext.path.find("/ui_capital_") != std::string::npos) {
                ext.sets_werehog = true;
                ext.werehog_val = false;
                ext.stage_tag = "hub";
            } else if (ext.path.find("/ui_title") != std::string::npos) {
                ext.sets_werehog = true;
                ext.werehog_val = false;
                ext.stage_tag = "title";
            }
            if (ext.path.size() >= 4) {
                const std::string tail = ext.path.substr(ext.path.size() - 4);
                if (tail == ".adx" || tail == ".aix" || tail == ".sfd" ||
                    tail == ".ADX" || tail == ".AIX" || tail == ".SFD") {
                    ext.is_audio_stream = true;
                }
            }
            if (ext.path.find("sonic_result.onz") != std::string::npos ||
                ext.path.find("werehog_result.onz") != std::string::npos) {
                result_extents_.push_back(idx);
            }
            ext.has_discord = (ext.path.find("ui_title") != std::string::npos ||
                               ext.path.find("ui_option") != std::string::npos ||
                               ext.path.find("stage") != std::string::npos);
        }
        last_extent_idx_ = SIZE_MAX;
        last_notified_idx_ = SIZE_MAX;
        last_prefetched_stage_.clear();
        audio_prefetched_until_.clear();
        ensure_cache_budget();
        start_prefetch_thread();
        std::cout << "Disc map: " << extents_.size() << " extents (DOL @0x" << std::hex << dol_off
                  << ", FST @0x" << fst_off << std::dec << ")\n";
    }

    ~Disc() {
        stop_prefetch_thread();
        for (auto& s : open_cache_) {
            if (s.fd >= 0) {
                ::close(s.fd);
                s.fd = -1;
            }
        }
    }

    bool read(uint8_t* dst, uint64_t off, uint32_t len) {
        const uint64_t end = off + len;
        if (last_extent_idx_ < extents_.size()) {
            const Extent& cur = extents_[last_extent_idx_];
            if (cur.off <= off && end <= cur.off + cur.size) {
                return read_extent(last_extent_idx_, dst, off - cur.off, len);
            }
        }
        auto it = std::upper_bound(extents_.begin(), extents_.end(), off,
                                   [](uint64_t o, const Extent& e) { return o < e.off; });
        if (it != extents_.begin()) --it;
        if (it != extents_.end() && it->off <= off && end <= it->off + it->size) {
            const size_t idx = static_cast<size_t>(it - extents_.begin());
            last_extent_idx_ = idx;
            return read_extent(idx, dst, off - it->off, len);
        }
        std::memset(dst, 0, len);
        bool any = false;
        for (; it != extents_.end() && it->off < end; ++it) {
            const uint64_t lo = std::max(off, it->off);
            const uint64_t hi = std::min(end, it->off + it->size);
            if (lo >= hi) continue;
            const size_t idx = static_cast<size_t>(it - extents_.begin());
            last_extent_idx_ = idx;
            read_extent(idx, dst + (lo - off), lo - it->off, uint32_t(hi - lo));
            any = true;
        }
        return any;
    }

    const std::vector<uint8_t>& boot() const { return boot_; }
    const std::vector<uint8_t>& tmd() const { return tmd_; }

private:
    struct Extent {
        uint64_t off;
        uint64_t size;
        std::string path;
        bool sets_werehog = false;
        bool werehog_val = false;
        bool has_discord = false;
        bool is_audio_stream = false;
        std::string stage_tag;
        std::string stage_dir;
    };
    struct PrefetchJob {
        size_t ext_idx = 0;
        uint64_t blk_start = 0;
        uint64_t blk_end = 0;  // exclusive
    };
    static constexpr uint64_t kBlockSize = 256ULL * 1024u;  // 256 KB blocks

    static uint32_t be32(const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    }
    static std::vector<uint8_t> slurp(const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    }
    void add(uint64_t off, const std::string& path) {
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        if (!ec) {
            Extent ext;
            ext.off = off;
            ext.size = size;
            ext.path = path;
            extents_.push_back(std::move(ext));
        }
    }
    static size_t detect_ram_cache_budget() {
        std::ifstream f("/proc/meminfo");
        std::string key;
        size_t kb = 0;
        while (f >> key >> kb) {
            if (key == "MemTotal:") break;
            f.ignore(256, '\n');
        }
        const size_t gb = kb / (1024u * 1024u);
        if (gb >= 24) return 4ULL * 1024u * 1024u * 1024u;  // 4 GB on 32 GB+ systems
        if (gb >= 14) return 2ULL * 1024u * 1024u * 1024u;  // 2 GB on 16 GB systems
        if (gb >= 7) return 512ULL * 1024u * 1024u;         // 512 MB on 8 GB systems
        return 128ULL * 1024u * 1024u;                      // 128 MB on low-RAM systems
    }
    int open_fd(size_t ext_idx) {
        const Extent& ext = extents_[ext_idx];
        ++open_tick_;
        size_t lru = 0;
        for (size_t i = 0; i < open_cache_.size(); ++i) {
            if (open_cache_[i].ext_idx == ext_idx && open_cache_[i].fd >= 0) {
                open_cache_[i].used = open_tick_;
                return open_cache_[i].fd;
            }
            if (open_cache_[i].used < open_cache_[lru].used) lru = i;
        }
        auto& slot = open_cache_[lru];
        if (slot.fd >= 0) ::close(slot.fd);
        slot.fd = ::open(ext.path.c_str(), O_RDONLY);
        slot.ext_idx = ext_idx;
        slot.used = open_tick_;
        return slot.fd;
    }
    void ensure_cache_budget() {
        std::lock_guard lk(cache_mtx_);
        if (ram_budget_ == 0) {
            ram_budget_ = detect_ram_cache_budget();
            max_blocks_ = std::max<size_t>(256u, ram_budget_ / kBlockSize);
            block_index_.reserve(max_blocks_);
            slots_.reserve(std::min<size_t>(max_blocks_, 2048u));
        }
    }
    void insert_block_locked(uint64_t key, std::vector<uint8_t>&& buf) {
        if (block_index_.find(key) != block_index_.end()) return;
        uint32_t slot_idx = 0;
        if (slots_.size() < max_blocks_) {
            slot_idx = static_cast<uint32_t>(slots_.size());
            slots_.emplace_back();
        } else {
            while (slots_[clock_hand_].ref != 0) {
                slots_[clock_hand_].ref = 0;
                if (++clock_hand_ >= slots_.size()) clock_hand_ = 0;
            }
            slot_idx = static_cast<uint32_t>(clock_hand_);
            if (++clock_hand_ >= slots_.size()) clock_hand_ = 0;
            block_index_.erase(slots_[slot_idx].key);
        }
        CacheSlot& slot = slots_[slot_idx];
        slot.key = key;
        slot.ref = 1;
        slot.data = std::move(buf);
        block_index_.emplace(key, slot_idx);
    }
    void enqueue_prefetch(size_t ext_idx, uint64_t blk_start, uint64_t blk_end, bool high_prio = false) {
        if (ext_idx >= extents_.size() || blk_start >= blk_end) return;
        {
            std::lock_guard lk(prefetch_mtx_);
            if (prefetch_q_.size() >= 256u) return;
            if (high_prio) prefetch_q_.push_front({ext_idx, blk_start, blk_end});
            else prefetch_q_.push_back({ext_idx, blk_start, blk_end});
        }
        prefetch_cv_.notify_one();
    }
    void start_prefetch_thread() {
        if (prefetch_thread_.joinable()) return;
        prefetch_stop_ = false;
        prefetch_thread_ = std::thread([this]() { prefetch_worker(); });
    }
    void stop_prefetch_thread() {
        if (!prefetch_thread_.joinable()) return;
        {
            std::lock_guard lk(prefetch_mtx_);
            prefetch_stop_ = true;
        }
        prefetch_cv_.notify_all();
        prefetch_thread_.join();
    }
    void prefetch_worker() {
        std::array<OpenSlot, 8> pf_fds{};
        uint64_t pf_tick = 0;
        auto pf_open = [&](size_t ext_idx) -> int {
            ++pf_tick;
            size_t lru = 0;
            for (size_t i = 0; i < pf_fds.size(); ++i) {
                if (pf_fds[i].ext_idx == ext_idx && pf_fds[i].fd >= 0) {
                    pf_fds[i].used = pf_tick;
                    return pf_fds[i].fd;
                }
                if (pf_fds[i].used < pf_fds[lru].used) lru = i;
            }
            auto& slot = pf_fds[lru];
            if (slot.fd >= 0) ::close(slot.fd);
            slot.fd = ::open(extents_[ext_idx].path.c_str(), O_RDONLY);
            slot.ext_idx = ext_idx;
            slot.used = pf_tick;
            return slot.fd;
        };
        for (;;) {
            PrefetchJob job;
            {
                std::unique_lock lk(prefetch_mtx_);
                prefetch_cv_.wait(lk, [&]() { return prefetch_stop_ || !prefetch_q_.empty(); });
                if (prefetch_stop_) break;
                job = prefetch_q_.front();
                prefetch_q_.pop_front();
            }
            if (job.ext_idx >= extents_.size()) continue;
            const Extent& ext = extents_[job.ext_idx];
            const uint64_t total_blks = (ext.size + kBlockSize - 1u) / kBlockSize;
            const uint64_t end_blk = std::min(job.blk_end, total_blks);
            int fd = -1;
            for (uint64_t b = job.blk_start; b < end_blk; ++b) {
                if (prefetch_stop_) break;
                const uint64_t key = (uint64_t(job.ext_idx) << 28) | b;
                {
                    std::lock_guard lk(cache_mtx_);
                    if (block_index_.find(key) != block_index_.end()) continue;
                }
                if (fd < 0) {
                    fd = pf_open(job.ext_idx);
                    if (fd < 0) break;
                }
                const uint64_t blk_start_off = b * kBlockSize;
                const size_t blk_len = size_t(std::min<uint64_t>(kBlockSize, ext.size - blk_start_off));
                std::vector<uint8_t> buf(blk_len);
                size_t got = 0;
                while (got < blk_len) {
                    const ssize_t r = ::pread(fd, buf.data() + got, blk_len - got, off_t(blk_start_off + got));
                    if (r <= 0) break;
                    got += size_t(r);
                }
                if (got < blk_len) std::memset(buf.data() + got, 0, blk_len - got);
                std::lock_guard lk(cache_mtx_);
                insert_block_locked(key, std::move(buf));
            }
        }
        for (auto& s : pf_fds) {
            if (s.fd >= 0) ::close(s.fd);
        }
    }
    bool read_extent(size_t ext_idx, uint8_t* dst, uint64_t rel_off, uint32_t len) {
        const Extent& ext = extents_[ext_idx];
        if (!ext.is_audio_stream) gxgl::note_loading_io();
        if (ext_idx != last_notified_idx_) {
            last_notified_idx_ = ext_idx;
            if (ext.has_discord) discord::note_archive(ext.path);
            if (ext.sets_werehog) gxgl::set_werehog(ext.werehog_val, ext.stage_tag);
        }
        if (!ext.stage_dir.empty() && ext.stage_dir != last_prefetched_stage_) {
            last_prefetched_stage_ = ext.stage_dir;
            auto sit = stage_extents_.find(ext.stage_dir);
            if (sit != stage_extents_.end()) {
                uint64_t tot_bytes = 0;
                for (size_t sidx : sit->second) {
                    const uint64_t nb = (extents_[sidx].size + kBlockSize - 1u) / kBlockSize;
                    tot_bytes += extents_[sidx].size;
                    enqueue_prefetch(sidx, 0, nb, false);
                }
                for (size_t ridx : result_extents_) {
                    const uint64_t nb = (extents_[ridx].size + kBlockSize - 1u) / kBlockSize;
                    enqueue_prefetch(ridx, 0, nb, false);
                }
                std::printf("[DVD] prefetching %s (%zu files, %.1fMB) + results in background\n",
                            ext.stage_dir.c_str(), sit->second.size(), double(tot_bytes) / (1024.0 * 1024.0));
            }
        }
        if (ram_budget_ == 0) ensure_cache_budget();
        uint32_t done = 0;
        bool had_disk_miss = false;
        uint64_t last_blk_read = 0;
        while (done < len) {
            const uint64_t cur_off = rel_off + done;
            if (cur_off >= ext.size) {
                std::memset(dst + done, 0, len - done);
                break;
            }
            const uint64_t blk_idx = cur_off / kBlockSize;
            last_blk_read = blk_idx;
            const uint64_t blk_off = cur_off % kBlockSize;
            const uint64_t blk_start = blk_idx * kBlockSize;
            const size_t blk_len = size_t(std::min<uint64_t>(kBlockSize, ext.size - blk_start));
            const uint64_t key = (uint64_t(ext_idx) << 28) | blk_idx;
            const size_t take = std::min<size_t>(len - done, blk_len - size_t(blk_off));
            bool hit = false;
            {
                std::lock_guard lk(cache_mtx_);
                auto it = block_index_.find(key);
                if (it != block_index_.end()) {
                    CacheSlot& slot = slots_[it->second];
                    slot.ref = 1;
                    std::memcpy(dst + done, slot.data.data() + blk_off, take);
                    hit = true;
                }
            }
            if (!hit) {
                had_disk_miss = true;
                const int fd = open_fd(ext_idx);
                if (fd < 0) return false;
                std::vector<uint8_t> buf(blk_len);
                size_t got = 0;
                while (got < blk_len) {
                    const ssize_t r = ::pread(fd, buf.data() + got, blk_len - got, off_t(blk_start + got));
                    if (r <= 0) break;
                    got += size_t(r);
                }
                if (got < blk_len) std::memset(buf.data() + got, 0, blk_len - got);
                std::memcpy(dst + done, buf.data() + blk_off, take);
                std::lock_guard lk(cache_mtx_);
                insert_block_locked(key, std::move(buf));
            }
            done += uint32_t(take);
        }
        if (ext.is_audio_stream) {
            const uint64_t total_blks = (ext.size + kBlockSize - 1u) / kBlockSize;
            uint64_t& pf_until = audio_prefetched_until_[ext_idx];
            if (last_blk_read + 4u >= pf_until && last_blk_read + 1u < total_blks) {
                const uint64_t start_b = std::max(last_blk_read + 1u, pf_until);
                const uint64_t end_b = std::min(total_blks, last_blk_read + 9u);  // 2 MB ahead
                if (start_b < end_b) {
                    enqueue_prefetch(ext_idx, start_b, end_b, true);
                    pf_until = end_b;
                }
            }
        }
        log::note_dvd_read(len, had_disk_miss, ext.path.c_str());
        return true;
    }

    struct OpenSlot {
        size_t ext_idx = SIZE_MAX;
        int fd = -1;
        uint64_t used = 0;
    };
    struct CacheSlot {
        uint64_t key = 0;
        std::vector<uint8_t> data;
        uint8_t ref = 0;
    };

    std::string dir_;
    std::vector<uint8_t> boot_, tmd_;
    std::vector<Extent> extents_;
    std::array<OpenSlot, 32> open_cache_{};
    uint64_t open_tick_ = 0;
    std::mutex cache_mtx_;
    std::unordered_map<uint64_t, uint32_t> block_index_;
    std::vector<CacheSlot> slots_;
    size_t ram_budget_ = 0;
    size_t max_blocks_ = 256u;
    size_t clock_hand_ = 0;
    size_t last_extent_idx_ = SIZE_MAX;
    size_t last_notified_idx_ = SIZE_MAX;
    std::unordered_map<std::string, std::vector<size_t>> stage_extents_;
    std::vector<size_t> result_extents_;
    std::string last_prefetched_stage_;
    std::unordered_map<size_t, uint64_t> audio_prefetched_until_;
    std::mutex prefetch_mtx_;
    std::condition_variable prefetch_cv_;
    std::deque<PrefetchJob> prefetch_q_;
    bool prefetch_stop_ = false;
    std::thread prefetch_thread_;
};

Disc g_disc;

struct DiDevice : Device {
    int32_t ioctl(WiiMemory& mem, uint32_t cmd, uint32_t in, uint32_t, uint32_t out, uint32_t out_len) override {
        const uint32_t op = mem.read8(in);
        (void)cmd;
        switch (op) {
            case 0x71: {  // Read: len, offset >> 2
                const uint32_t len = mem.read32(in + 4u);
                const uint64_t off = uint64_t(mem.read32(in + 8u)) << 2;
                uint8_t* dst = mem.translate(out, len);
                if (!dst) return 2;
                if (!g_disc.read(dst, off, len)) {
                    log_once("di/read" + hex(uint32_t(off >> 2)), "DI read outside known files @0x" + hex(uint32_t(off >> 2)));
                }
                return DI_SUCCESS;
            }
            case 0x70: {  // ReadDiskID
                const uint32_t n = std::min<uint32_t>(out_len ? out_len : 0x20u, 0x20u);
                if (uint8_t* dst = mem.translate(out, n)) std::memcpy(dst, g_disc.boot().data(), n);
                return DI_SUCCESS;
            }
            case 0x88:  // GetCoverStatus: disc inserted, cover closed
                if (out) mem.write32(out, 2u);
                return DI_SUCCESS;
            case 0x7A:  // GetCoverRegister
            case 0xE0:  // RequestError
            case 0x95:  // GetStatusRegister
                if (out) mem.write32(out, 0u);
                return DI_SUCCESS;
            case 0x12:  // Inquiry
                if (out) {
                    mem.zero_bytes(out, std::min<uint32_t>(out_len, 0x20u));
                    mem.write32(out, 0x00000002u);
                    mem.write32(out + 4u, 0x20060526u);
                }
                return DI_SUCCESS;
            case 0x8D:  // UnencryptedRead (outside the partition): not needed by the game
                if (out && out_len) mem.zero_bytes(out, out_len);
                return DI_SUCCESS;
            default:
                log_once("di/op" + hex(op), "/dev/di: command " + hex(op) + " -> success");
                return DI_SUCCESS;
        }
    }

    int32_t ioctlv(WiiMemory& mem, uint32_t cmd, uint32_t, uint32_t, const std::vector<Vec>& v) override {
        const uint32_t op = v.empty() ? cmd : mem.read8(v[0].addr);
        if (op == 0x8B) {  // OpenPartition: [in cmd, ticket, certs] [out TMD, ES error]
            if (v.size() >= 5) {
                const auto& tmd = g_disc.tmd();
                const uint32_t n = std::min<uint32_t>(v[3].len, static_cast<uint32_t>(tmd.size()));
                if (uint8_t* dst = mem.translate(v[3].addr, n)) std::memcpy(dst, tmd.data(), n);
                mem.write32(v[4].addr, 0u);
            }
            return DI_SUCCESS;
        }
        log_once("di/v" + hex(op), "/dev/di: ioctlv " + hex(op) + " -> success");
        return DI_SUCCESS;
    }
};

// ---------------------------------------------------------------------------------------------
// /dev/es

constexpr uint64_t kTitleId = 0x0001000052535650ULL;  // 00010000-RSVP

struct EsDevice : Device {
    int32_t ioctlv(WiiMemory& mem, uint32_t cmd, uint32_t nin, uint32_t, const std::vector<Vec>& v) override {
        switch (cmd) {
            case 0x20:  // GetTitleID
                if (v.size() > nin) mem.write64(v[nin].addr, kTitleId);
                return IPC_OK;
            case 0x1D: {  // GetDataDir
                const std::string dir = "/title/00010000/52535650/data";
                if (v.size() > nin) mem.write_bytes(v[nin].addr, dir.c_str(), static_cast<uint32_t>(dir.size() + 1));
                return IPC_OK;
            }
            case 0x12:  // GetNumTicketViews
            case 0x14:  // GetTMDViewSize
                if (v.size() > nin) mem.write32(v[nin].addr, cmd == 0x12 ? 1u : 0x5Cu);
                return IPC_OK;
            default:
                for (size_t i = nin; i < v.size(); ++i) mem.zero_bytes(v[i].addr, v[i].len);
                return Device::ioctlv(mem, cmd, nin, 0, v);
        }
    }
};

// ---------------------------------------------------------------------------------------------
// NAND: /dev/fs and files opened by path, backed by a host directory

fs::path g_nand_root;
std::unordered_map<std::string, std::vector<std::string>> g_dir_cache;

fs::path host_path(const std::string& nand_path) {
    std::string rel = nand_path;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    return g_nand_root / rel;
}

struct NandFile : Device {
    fs::path path;
    std::vector<uint8_t> data;
    uint32_t pos = 0;
    bool dirty = false;

    void flush() {
        if (!dirty) return;
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        dirty = false;
    }
    int32_t close() override {
        flush();
        return IPC_OK;
    }
    int32_t read(WiiMemory& mem, uint32_t addr, uint32_t len) override {
        const uint32_t n = std::min<uint32_t>(len, static_cast<uint32_t>(data.size()) - std::min<uint32_t>(pos, static_cast<uint32_t>(data.size())));
        if (n) mem.write_bytes(addr, data.data() + pos, n);
        pos += n;
        return static_cast<int32_t>(n);
    }
    int32_t write(WiiMemory& mem, uint32_t addr, uint32_t len) override {
        if (pos + len > data.size()) data.resize(pos + len);
        if (const uint8_t* src = mem.translate(addr, len)) std::memcpy(data.data() + pos, src, len);
        pos += len;
        dirty = true;
        flush();
        return static_cast<int32_t>(len);
    }
    int32_t seek(int32_t off, uint32_t whence) override {
        const int64_t base = whence == 0 ? 0 : whence == 1 ? pos : static_cast<int64_t>(data.size());
        const int64_t np = base + off;
        if (np < 0 || np > static_cast<int64_t>(data.size())) return -101;  // FS_EINVAL
        pos = static_cast<uint32_t>(np);
        return static_cast<int32_t>(pos);
    }
    int32_t ioctl(WiiMemory& mem, uint32_t cmd, uint32_t, uint32_t, uint32_t out, uint32_t) override {
        if (cmd == 0x0B) {  // GetFileStats
            mem.write32(out, static_cast<uint32_t>(data.size()));
            mem.write32(out + 4u, pos);
            return IPC_OK;
        }
        return Device::ioctl(mem, cmd, 0, 0, out, 0);
    }
};

struct FsDevice : Device {
    int32_t ioctl(WiiMemory& mem, uint32_t cmd, uint32_t in, uint32_t, uint32_t out, uint32_t out_len) override {
        std::error_code ec;
        switch (cmd) {
            case 0x02:  // GetStats
                mem.zero_bytes(out, std::min<uint32_t>(out_len, 0x1Cu));
                mem.write32(out + 0u, 0x4000u);   // cluster size
                mem.write32(out + 4u, 0x4000u);   // free clusters
                mem.write32(out + 8u, 0x100u);    // used clusters
                mem.write32(out + 20u, 0x1000u);  // free inodes
                mem.write32(out + 24u, 0x100u);   // used inodes
                return IPC_OK;
            case 0x03:    // CreateDir (attribute block: path at +6)
            case 0x09: {  // CreateFile
                const fs::path p = host_path(read_cstr(mem, in + 6u, 64u));
                if (fs::exists(p)) return FS_EEXIST;
                if (cmd == 0x03) {
                    fs::create_directories(p, ec);
                } else {
                    fs::create_directories(p.parent_path(), ec);
                    std::ofstream(p, std::ios::binary);
                }
                g_dir_cache.clear();
                return IPC_OK;
            }
            case 0x05:  // SetAttr
            case 0x0D:  // Shutdown
                return IPC_OK;
            case 0x06: {  // GetAttr: out = attribute block
                const std::string np = read_cstr(mem, in, 64u);
                if (!fs::exists(host_path(np))) return FS_ENOENT;
                mem.zero_bytes(out, std::min<uint32_t>(out_len, 0x4Cu));
                mem.write32(out, 0x1000u);
                mem.write16(out + 4u, 0x3031u);
                mem.write_bytes(out + 6u, np.c_str(), static_cast<uint32_t>(std::min<size_t>(np.size(), 63)));
                mem.write8(out + 70u, 3u);
                mem.write8(out + 71u, 3u);
                mem.write8(out + 72u, 1u);
                return IPC_OK;
            }
            case 0x07: {  // Delete
                const fs::path p = host_path(read_cstr(mem, in, 64u));
                if (!fs::exists(p)) return FS_ENOENT;
                fs::remove_all(p, ec);
                g_dir_cache.clear();
                return IPC_OK;
            }
            case 0x08: {  // Rename: old[64], new[64]
                const fs::path from = host_path(read_cstr(mem, in, 64u));
                const fs::path to = host_path(read_cstr(mem, in + 64u, 64u));
                if (!fs::exists(from)) return FS_ENOENT;
                fs::create_directories(to.parent_path(), ec);
                fs::remove_all(to, ec);
                fs::rename(from, to, ec);
                g_dir_cache.clear();
                return ec ? FS_ENOENT : IPC_OK;
            }
            default:
                return Device::ioctl(mem, cmd, in, 0, out, out_len);
        }
    }

    int32_t ioctlv(WiiMemory& mem, uint32_t cmd, uint32_t nin, uint32_t nio, const std::vector<Vec>& v) override {
        if (cmd == 0x04 && !v.empty()) {  // ReadDir: [path, (maxcount)] [(names), count]
            const fs::path p = host_path(read_cstr(mem, v[0].addr, 64u));
            const std::string key = p.generic_string();
            auto it = g_dir_cache.find(key);
            if (it == g_dir_cache.end()) {
                if (!fs::is_directory(p)) return FS_ENOENT;
                std::vector<std::string> sorted;
                for (const auto& e : fs::directory_iterator(p)) sorted.push_back(e.path().filename().string());
                std::sort(sorted.begin(), sorted.end());
                it = g_dir_cache.emplace(key, std::move(sorted)).first;
            }
            const std::vector<std::string>& names = it->second;
            if (nin == 1 && nio == 1) {
                mem.write32(v[1].addr, static_cast<uint32_t>(names.size()));
            } else if (v.size() >= 4) {
                const uint32_t max = mem.read32(v[1].addr);
                uint32_t off = 0, n = 0;
                for (; n < names.size() && n < max; ++n) {
                    mem.write_bytes(v[2].addr + off, names[n].c_str(), static_cast<uint32_t>(names[n].size() + 1));
                    off += static_cast<uint32_t>(names[n].size() + 1);
                }
                mem.write32(v[3].addr, n);
            }
            return IPC_OK;
        }
        if (cmd == 0x0C && v.size() >= 3) {  // GetUsage: [path] [blocks, inodes]
            const fs::path p = host_path(read_cstr(mem, v[0].addr, 64u));
            if (!fs::exists(p)) return FS_ENOENT;
            uint64_t bytes = 0;
            uint32_t inodes = 1;
            std::error_code ec;
            if (fs::is_directory(p)) {
                for (const auto& e : fs::recursive_directory_iterator(p, ec)) {
                    ++inodes;
                    if (e.is_regular_file()) bytes += e.file_size();
                }
            }
            mem.write32(v[1].addr, static_cast<uint32_t>((bytes + 0x3FFFu) / 0x4000u));
            mem.write32(v[2].addr, inodes);
            return IPC_OK;
        }
        return Device::ioctlv(mem, cmd, nin, nio, v);
    }
};

// ---------------------------------------------------------------------------------------------

struct StmDevice : Device {
    bool event_hook = false;
    int32_t ioctl(WiiMemory& mem, uint32_t cmd, uint32_t in, uint32_t, uint32_t out, uint32_t out_len) override {
        if (event_hook && cmd == 0x1000) return kNoReply;  // answered only on power/reset events
        if (out && out_len) mem.zero_bytes(out, out_len);
        (void)in;
        return IPC_OK;
    }
};

constexpr int32_t kMaxFds = 32;
std::array<std::unique_ptr<Device>, kMaxFds> g_fds;
bool g_trace = false;

int32_t open_device(WiiMemory& mem, const std::string& path, uint32_t mode) {
    std::unique_ptr<Device> dev;
    if (path == "/dev/di") {
        dev = std::make_unique<DiDevice>();
    } else if (path == "/dev/es") {
        dev = std::make_unique<EsDevice>();
    } else if (path == "/dev/fs") {
        dev = std::make_unique<FsDevice>();
    } else if (path == "/dev/stm/immediate" || path == "/dev/stm/eventhook") {
        auto stm = std::make_unique<StmDevice>();
        stm->event_hook = path == "/dev/stm/eventhook";
        dev = std::move(stm);
    } else if (path.rfind("/dev/", 0) == 0) {
        log_once("open" + path, "open " + path + " -> not emulated (ENOENT)");
        return IPC_ENOENT;
    } else {
        const fs::path p = host_path(path);
        if (!fs::is_regular_file(p)) {
            log_once("open" + path, "open NAND " + path + " -> not found");
            return FS_ENOENT;
        }
        auto file = std::make_unique<NandFile>();
        file->path = p;
        std::ifstream f(p, std::ios::binary);
        file->data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        dev = std::move(file);
    }
    (void)mem;
    dev->name = path;
    int32_t fd = 0;
    while (fd < kMaxFds && g_fds[fd] != nullptr) ++fd;
    if (fd >= kMaxFds) return IPC_EINVAL;
    if (g_trace || path.rfind("/dev/", 0) != 0) {
        std::cout << "  [IOS] open " << path << " (mode " << mode << ") -> fd " << fd << "\n";
    }
    g_fds[fd] = std::move(dev);
    return fd;
}

int32_t process(WiiMemory& mem, uint32_t req) {
    const uint32_t cmd = mem.read32(req);
    const int32_t fd = static_cast<int32_t>(mem.read32(req + 8u));
    uint32_t a[5];
    for (uint32_t i = 0; i < 5u; ++i) a[i] = mem.read32(req + 12u + i * 4u);

    if (cmd == kCmdOpen) return open_device(mem, read_cstr(mem, to_virtual(a[0])), a[1]);

    if (fd < 0 || fd >= kMaxFds || g_fds[fd] == nullptr) return IPC_EINVAL;
    Device& dev = *g_fds[fd];
    switch (cmd) {
        case kCmdClose: {
            const int32_t r = dev.close();
            g_fds[fd].reset();
            return r;
        }
        case kCmdRead: return dev.read(mem, to_virtual(a[0]), a[1]);
        case kCmdWrite: return dev.write(mem, to_virtual(a[0]), a[1]);
        case kCmdSeek: return dev.seek(static_cast<int32_t>(a[0]), a[1]);
        case kCmdIoctl:
            return dev.ioctl(mem, a[0], a[1] ? to_virtual(a[1]) : 0u, a[2], a[3] ? to_virtual(a[3]) : 0u, a[4]);
        case kCmdIoctlv: {
            const uint32_t vec = to_virtual(a[3]);
            const uint32_t nvec = a[1] + a[2];
            std::vector<Vec> v;
            v.reserve(nvec);
            for (uint32_t i = 0; i < nvec; ++i) {
                const uint32_t p = mem.read32(vec + i * 8u);
                const uint32_t va = p ? to_virtual(p) : 0u;
                mem.write32(vec + i * 8u, va);  // the reply handler hands virtual pointers back
                v.push_back({va, mem.read32(vec + i * 8u + 4u)});
            }
            mem.write32(req + 24u, vec);
            return dev.ioctlv(mem, a[0], a[1], a[2], v);
        }
        default:
            log_once("cmd" + hex(cmd), "unknown IPC command " + hex(cmd));
            return IPC_EINVAL;
    }
}

void ios_async_reply_irq(PPCContext& ictx, WiiMemory& m, uint64_t arg) {
    const uint32_t req = static_cast<uint32_t>(arg);
    const uint32_t cb = m.read32(req + 32u);
    if (cb) {
        ictx.r[3] = m.read32(req + 4u);
        ictx.r[4] = m.read32(req + 36u);
        swa_call(ictx, m, cb);
    }
    ictx.r[3] = m.read32(kIpcHeapAddr);
    ictx.r[4] = req;
    swa_call(ictx, m, kIosFree);
}

// __ios_Ipc2(req, cb): cb == 0 means synchronous (caller frees req), otherwise the reply
// handler calls req->cb(result, req->cbArg) in interrupt context and frees req.
void hle_ios_ipc2(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t req = ctx.r[3];
    const uint32_t async_cb = ctx.r[4];
    if (req == 0u) {
        ctx.r[3] = static_cast<uint32_t>(IPC_EINVAL);
        return;
    }
    const int32_t result = process(mem, req);
    if (g_trace) {
        std::cout << "  [IOS] req 0x" << std::hex << req << " cmd " << mem.read32(req) << " fd "
                  << static_cast<int32_t>(mem.read32(req + 8u)) << " arg0 0x" << mem.read32(req + 12u)
                  << std::dec << " -> " << result << (async_cb ? " (async)" : "") << "\n";
    }
    if (result == kNoReply) {
        ctx.r[3] = 0u;
        return;
    }
    mem.write32(req + 4u, static_cast<uint32_t>(result));
    if (async_cb == 0u) {
        ctx.r[3] = static_cast<uint32_t>(result);
        PPCContext fctx = ctx;
        fctx.r[3] = mem.read32(kIpcHeapAddr);
        fctx.r[4] = req;
        swa_call(fctx, mem, kIosFree);
        return;
    }
    sched_post_interrupt(&ios_async_reply_irq, uint64_t(req));
    ctx.r[3] = static_cast<uint32_t>(IPC_OK);
}

}  // namespace

void ios_register_hle(const std::string& data_dir, const std::string& nand_dir) {
    const char* env = std::getenv("SWA_TRACE_IOS");
    g_trace = env && env[0] == '1';
    g_disc.load(data_dir);
    g_nand_root = fs::absolute(nand_dir);
    std::error_code ec;
    fs::create_directories(g_nand_root, ec);
    swa_register_func(kIosIpc2, &hle_ios_ipc2);
}

}  // namespace swa
