#include "ios_hle.hpp"

#include "discord_rpc.hpp"
#include "gx_gl.hpp"
#include "os_sched.hpp"
#include "sdk_hle.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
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
                extents_.push_back({uint64_t(be32(e + 4)) << 2, be32(e + 8), data_dir + "/files" + full});
            }
        }
        std::sort(extents_.begin(), extents_.end(), [](const Extent& a, const Extent& b) { return a.off < b.off; });
        std::cout << "Disc map: " << extents_.size() << " extents (DOL @0x" << std::hex << dol_off
                  << ", FST @0x" << fst_off << std::dec << ")\n";
    }

    bool read(uint8_t* dst, uint64_t off, uint32_t len) {
        const uint64_t end = off + len;
        auto it = std::upper_bound(extents_.begin(), extents_.end(), off,
                                   [](uint64_t o, const Extent& e) { return o < e.off; });
        if (it != extents_.begin()) --it;
        if (it != extents_.end() && it->off <= off && end <= it->off + it->size) {
            std::ifstream& f = open(it->path);
            f.clear();
            f.seekg(static_cast<std::streamoff>(off - it->off));
            f.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(len));
            return true;
        }
        std::memset(dst, 0, len);
        bool any = false;
        for (; it != extents_.end() && it->off < end; ++it) {
            const uint64_t lo = std::max(off, it->off);
            const uint64_t hi = std::min(end, it->off + it->size);
            if (lo >= hi) continue;
            std::ifstream& f = open(it->path);
            f.clear();
            f.seekg(static_cast<std::streamoff>(lo - it->off));
            f.read(reinterpret_cast<char*>(dst + (lo - off)), static_cast<std::streamsize>(hi - lo));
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
    };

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
        if (!ec) extents_.push_back({off, size, path});
    }
    std::ifstream& open(const std::string& path) {
        gxgl::note_loading_io();
        ++open_tick_;
        size_t lru = 0;
        for (size_t i = 0; i < open_cache_.size(); ++i) {
            if (open_cache_[i].path == path) {
                open_cache_[i].used = open_tick_;
                return open_cache_[i].stream;
            }
            if (open_cache_[i].used < open_cache_[lru].used) lru = i;
        }
        // The stage folder tells which character is played: stage0xx day (Sonic), stage1xx night (Werehog)
        discord::note_archive(path);
        if (const size_t at = path.find("/load_main_game/stage"); at != std::string::npos && at + 21 < path.size())
            gxgl::set_werehog(path[at + 21] == '1', path.substr(at + 16));
        auto& slot = open_cache_[lru];
        slot.stream.close();
        if (slot.buf.empty()) slot.buf.resize(65536);
        slot.stream.rdbuf()->pubsetbuf(slot.buf.data(), std::streamsize(slot.buf.size()));
        slot.stream.open(path, std::ios::binary);
        slot.path = path;
        slot.used = open_tick_;
        return slot.stream;
    }

    struct OpenSlot {
        std::string path;
        std::ifstream stream;
        std::vector<char> buf;
        uint64_t used = 0;
    };

    std::string dir_;
    std::vector<uint8_t> boot_, tmd_;
    std::vector<Extent> extents_;
    std::array<OpenSlot, 32> open_cache_{};
    uint64_t open_tick_ = 0;
};

Disc g_disc;

struct DiDevice : Device {
    int32_t ioctl(WiiMemory& mem, uint32_t cmd, uint32_t in, uint32_t, uint32_t out, uint32_t out_len) override {
        const uint32_t op = mem.read8(in);
        (void)cmd;
        switch (op) {
            case 0x71: {  // Read: len, offset >> 2
                gxgl::note_loading_io();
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
                return IPC_OK;
            }
            case 0x08: {  // Rename: old[64], new[64]
                const fs::path from = host_path(read_cstr(mem, in, 64u));
                const fs::path to = host_path(read_cstr(mem, in + 64u, 64u));
                if (!fs::exists(from)) return FS_ENOENT;
                fs::create_directories(to.parent_path(), ec);
                fs::remove_all(to, ec);
                fs::rename(from, to, ec);
                return ec ? FS_ENOENT : IPC_OK;
            }
            default:
                return Device::ioctl(mem, cmd, in, 0, out, out_len);
        }
    }

    int32_t ioctlv(WiiMemory& mem, uint32_t cmd, uint32_t nin, uint32_t nio, const std::vector<Vec>& v) override {
        if (cmd == 0x04 && !v.empty()) {  // ReadDir: [path, (maxcount)] [(names), count]
            const fs::path p = host_path(read_cstr(mem, v[0].addr, 64u));
            if (!fs::is_directory(p)) return FS_ENOENT;
            std::vector<std::string> names;
            for (const auto& e : fs::directory_iterator(p)) names.push_back(e.path().filename().string());
            std::sort(names.begin(), names.end());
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
            std::vector<Vec> v;
            for (uint32_t i = 0; i < a[1] + a[2]; ++i) {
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
    sched_post_interrupt([req](PPCContext& ictx, WiiMemory& m) {
        const uint32_t cb = m.read32(req + 32u);
        if (cb) {
            ictx.r[3] = m.read32(req + 4u);
            ictx.r[4] = m.read32(req + 36u);
            swa_call(ictx, m, cb);
        }
        ictx.r[3] = m.read32(kIpcHeapAddr);
        ictx.r[4] = req;
        swa_call(ictx, m, kIosFree);
    });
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
