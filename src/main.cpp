#include "dol_loader.hpp"
#include "dvd_hle.hpp"
#include "generated/recomp_funcs.hpp"
#include "gfx_config.hpp"
#include "gx.hpp"
#include "input_remap.hpp"
#include "installer.hpp"
#include "ios_hle.hpp"
#include "logger.hpp"
#include "memory.hpp"
#include "ppc_context.hpp"
#include "rso_loader.hpp"
#include "sdk_hle.hpp"
#include "ui_game_assets.hpp"
#include "ui_text.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iomanip>
#include <iostream>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

int main(int argc, char** argv) {
    swa_enable_non_ieee_mode();
    bool run_tests = false;
    bool force_installer = false;
    std::string data_dir = "extracted/DATA";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--test") {
            run_tests = true;
        } else if (arg == "--install" || arg == "--installer") {
            force_installer = true;
        } else {
            data_dir = arg;
        }
    }
    if (!run_tests) swa::log::init(argc, argv);
    if (!run_tests && (force_installer || !swa::installer::is_game_installed(data_dir))) {
        if (!swa::installer::run(data_dir)) {
            swa::log::flush();
            return 0;
        }
    }
    swa::ui::set_game_data_dir(data_dir);  // game textures used by the Graphics Settings menu
    const std::string dol_path = data_dir + "/sys/main.dol";
    const std::string sel_path = data_dir + "/files/ProjectSWA_R.sel";
    const std::string rso_path = data_dir + "/files/moduleA.rso";

    swa::WiiMemory mem;
    uint32_t entry_point = 0;
    bool rso_reloc_ok = false;
    {
        swa::DolInfo dol;
        if (!swa::load_dol(dol_path, mem, dol)) {
            return 1;
        }
        entry_point = dol.entry_point;

        std::cout << "Loaded main.dol:\n";
        std::cout << "  Entry Point: 0x" << std::hex << std::setw(8) << std::setfill('0')
                  << dol.entry_point << "\n";
        std::cout << "  Sections:    " << std::dec << dol.sections.size() << "\n";
        std::cout << "  BSS:         0x" << std::hex << dol.bss_addr << " (" << std::dec
                  << dol.bss_size << " bytes)\n";

        std::cout << "\nFirst 8 instructions at __start (0x" << std::hex << dol.entry_point << "):\n";
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t pc = dol.entry_point + i * 4;
            std::cout << "  0x" << std::setw(8) << std::setfill('0') << pc << ": 0x"
                      << std::setw(8) << std::setfill('0') << mem.read32(pc) << "\n";
        }

        swa::RsoModule sel;
        if (!swa::load_rso_metadata(sel_path, &dol, sel)) {
            return 1;
        }
        std::cout << "\nLoaded SEL (" << sel.name << "): " << std::dec << sel.exports.size()
                  << " exported symbols\n";

        swa::RsoModule rso;
        if (!swa::load_rso_into_memory(rso_path, mem, 0x90000000u, sel, rso)) {
            return 1;
        }
        std::cout << "Loaded & relocated RSO (" << rso.name << ") at 0x" << std::hex << rso.base_vaddr
                  << " (" << std::dec << (rso.total_mapped_size / 1024) << " KB):\n"
                  << "  Exports: " << rso.exports.size() << ", Imports: " << rso.imports.size() << "\n"
                  << "  Applied relocs: " << rso.applied_internal << "/" << rso.internal_relocs
                  << " internal, " << rso.applied_external << "/" << rso.external_relocs
                  << " external\n";

        uint32_t resolved = 0;
        for (const auto& imp : rso.imports) {
            if (sel.symbol_map.count(imp.name)) {
                ++resolved;
            }
        }
        std::cout << "Resolved moduleA.rso imports against ProjectSWA_R.sel: " << resolved << "/"
                  << rso.imports.size() << "\n";
        rso_reloc_ok = (rso.applied_internal == rso.internal_relocs &&
                        rso.applied_external == rso.external_relocs);
    }

    swa::DvdFst fst;
    if (fst.load(data_dir)) {
        std::cout << "Loaded DVD FST: " << fst.entry_count() << " entries"
                  << " (moduleA.rso entrynum=" << fst.path_to_entrynum("/moduleA.rso") << ")\n";
        swa::swa_set_dvd_fst(&fst);
    }

    // Apploader: place the raw FST at the top of the MEM1 arena (*0x80000038 read by __DVDFSInit)
    {
        std::ifstream f(data_dir + "/sys/fst.bin", std::ios::binary);
        const std::vector<char> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (raw.empty() || raw.size() > swa::FST_MAX_SIZE) {
            std::cerr << "fst.bin missing or larger than " << swa::FST_MAX_SIZE << " bytes\n";
            return 1;
        }
        mem.write_bytes(swa::FST_VADDR, raw.data(), static_cast<uint32_t>(raw.size()));
    }

    // Register statically recompiled functions, then HLE SDK overrides
    swa::swa_init_low_memory(mem);
    swa::recomp::register_lifted_functions();
    swa::swa_register_sdk_hle();
    const char* nand_env = std::getenv("SWA_NAND_DIR");
    swa::ios_register_hle(data_dir, nand_env ? nand_env : "nand");

    swa::PPCContext ctx;
    ctx.r[1] = 0x817FF000u;  // Top of MEM1 stack
    swa::swa_set_thread_context(&ctx, &mem);

    // Test 1: Run lifted memset (0x8000443C -> __fill_mem 0x80004388) on MEM1 scratch area
    constexpr uint32_t TEST_BUF1 = 0x80900000u;
    constexpr uint32_t TEST_BUF2 = 0x80900100u;
    ctx.r[3] = TEST_BUF1;
    ctx.r[4] = 0x5Au;
    ctx.r[5] = 64u;
    swa::swa_call(ctx, mem, 0x8000443Cu);
    bool memset_ok = (ctx.r[3] == TEST_BUF1);
    for (uint32_t i = 0; i < 64; ++i) {
        if (mem.read8(TEST_BUF1 + i) != 0x5Au) memset_ok = false;
    }
    std::cout << "\n[Recomp Test] lifted memset(0x8000443C): "
              << (memset_ok ? "PASS" : "FAIL") << "\n";

    // Test 2: Run lifted memcpy (0x80004338)
    const std::string msg = "Sonic Unleashed Wii Recompiled!";
    mem.write_bytes(TEST_BUF1, msg.data(), static_cast<uint32_t>(msg.size() + 1));
    ctx.r[3] = TEST_BUF2;
    ctx.r[4] = TEST_BUF1;
    ctx.r[5] = static_cast<uint32_t>(msg.size() + 1);
    swa::swa_call(ctx, mem, 0x80004338u);
    std::string copied(reinterpret_cast<const char*>(mem.translate(TEST_BUF2)));
    std::cout << "[Recomp Test] lifted memcpy(0x80004338): "
              << (copied == msg ? "PASS" : "FAIL") << " (\"" << copied << "\")\n";

    // Test 3: Run HLE cosf (0x804226D0)
    ctx.f[1] = 0.0;
    swa::swa_call(ctx, mem, 0x804226D0u);
    std::cout << "[Recomp Test] HLE cosf(0.0): " << ctx.f[1] << "\n";

    if (run_tests) {
        assert(memset_ok);
        assert(copied == msg);
        assert(ctx.f[1] == 1.0);
        // Verify PPCContext CR/FP comparison semantics
        ctx.cmp_s(0, -5, 3);
        assert((ctx.cr[0] & 8u) != 0);  // LT
        ctx.cmp_u(1, 0x90000000u, 0x80000000u);
        assert((ctx.cr[1] & 4u) != 0);  // GT
        ctx.cmp_f(2, 1.5, 1.5);
        assert((ctx.cr[2] & 2u) != 0);  // EQ
        // Verify _savegpr_25 / _restgpr_25
        ctx.r[11] = 0x80900800u;
        ctx.r[25] = 0x12345678u;
        swa::swa_call(ctx, mem, 0x80416508u);
        ctx.r[25] = 0u;
        swa::swa_call(ctx, mem, 0x80416554u);
        assert(ctx.r[25] == 0x12345678u);
        assert(rso_reloc_ok);
        assert(fst.entry_count() == 5480);
        assert(fst.path_to_entrynum("./one_wii_lFRA/font/mission_title.onz") == 2742);
        assert(fst.path_to_entrynum("/one_wii_lFRA/font/../font/./mission_title.onz") == 2742);
        assert(fst.path_to_entrynum("font/mission_title.onz", 2711) == 2742);
        // Verify GQR paired-single quantization (u16 with scale 1/256 -> ld_type=5, ld_scale=8)
        // lfs/stfs must copy single denormals bit for bit (small integers stored in float fields), even with FTZ on
        for (const uint32_t bits : {0x00000001u, 0x00000005u, 0x007FFFFFu, 0x80000003u, 0x00400000u}) {
            const float back = swa::f64_to_f32(swa::f32_to_f64(std::bit_cast<float>(bits)));
            assert(std::bit_cast<uint32_t>(back) == bits);
        }
        const uint32_t gqr_u16_div256 = (8u << 24) | (5u << 16) | (8u << 8) | 5u;
        mem.write_psq(TEST_BUF1, gqr_u16_div256, 0, 2.5f);
        mem.write_psq(TEST_BUF1, gqr_u16_div256, 1, 4.0f);
        assert(mem.read_psq(TEST_BUF1, gqr_u16_div256, 0) == 2.5f);
        assert(mem.read_psq(TEST_BUF1, gqr_u16_div256, 1) == 4.0f);
        // PSVECNormalize (0x803F3568): (3, 0, 4) -> (0.6, 0, 0.8)
        ctx.r[2] = 0x80877F80u;  // _SDA2_BASE_
        mem.write_f32(TEST_BUF1, 3.0f);
        mem.write_f32(TEST_BUF1 + 4, 0.0f);
        mem.write_f32(TEST_BUF1 + 8, 4.0f);
        ctx.r[3] = TEST_BUF1;
        ctx.r[4] = TEST_BUF2;
        swa::swa_call(ctx, mem, 0x803F3568u);
        std::printf("[Recomp Test] PSVECNormalize(3,0,4) = (%g %g %g)\n", mem.read_f32(TEST_BUF2), mem.read_f32(TEST_BUF2 + 4),
                    mem.read_f32(TEST_BUF2 + 8));
        std::fflush(stdout);
        assert(std::fabs(mem.read_f32(TEST_BUF2) - 0.6f) < 1e-4f && std::fabs(mem.read_f32(TEST_BUF2 + 8) - 0.8f) < 1e-4f);
        // FPSCR.NI (FTZ|DAZ): safe normalize 0x804AD758 of a tiny vector must hit its zero guard, not give inf
        mem.write_f32(TEST_BUF1, 3e-20f);
        mem.write_f32(TEST_BUF1 + 4, 2e-20f);
        mem.write_f32(TEST_BUF1 + 8, 1e-20f);
        ctx.r[3] = TEST_BUF2;
        ctx.r[4] = TEST_BUF1;
        swa::swa_call(ctx, mem, 0x804AD758u);
        std::printf("[Recomp Test] SafeNormalize(3e-20,2e-20,1e-20) = (%g %g %g)\n", mem.read_f32(TEST_BUF2),
                    mem.read_f32(TEST_BUF2 + 4), mem.read_f32(TEST_BUF2 + 8));
        std::fflush(stdout);
        assert(mem.read_f32(TEST_BUF2) == 0.0f && mem.read_f32(TEST_BUF2 + 8) == 0.0f);

        // Phase A Regression Suite: GfxConfig presets (0..7), atomic audio getters, 6-lang UI text, zero-Wii & Day/Night input
        namespace fs = std::filesystem;
        auto read_opt_file = [](const char* p, bool& existed) -> std::string {
            existed = fs::exists(p);
            if (!existed) return {};
            std::ifstream in(p, std::ios::binary);
            return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        };
        struct TestCfgBackup {
            std::atomic<bool> armed{false};
            bool gfx_existed = false;
            bool ctrl_existed = false;
            std::string gfx_bytes;
            std::string ctrl_bytes;
        };
        static TestCfgBackup s_cfg_backup;
        auto restore_all_backups = +[]() noexcept {
            if (!s_cfg_backup.armed.exchange(false, std::memory_order_acq_rel)) return;
            auto restore_fn = [](const char* path, bool existed, const std::string& bytes) noexcept {
#ifndef _WIN32
                if (existed) {
                    const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (fd >= 0) {
                        size_t off = 0;
                        const size_t total = bytes.size();
                        while (off < total) {
                            const ssize_t n = ::write(fd, bytes.data() + off, total - off);
                            if (n > 0) {
                                off += static_cast<size_t>(n);
                            } else if (n < 0 && errno == EINTR) {
                                continue;
                            } else {
                                break;
                            }
                        }
                        ::close(fd);
                    }
                } else {
                    ::unlink(path);
                }
#else
                if (existed) {
                    std::ofstream out(path, std::ios::binary | std::ios::trunc);
                    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                } else {
                    std::error_code ec;
                    std::filesystem::remove(path, ec);
                }
#endif
            };
            restore_fn("swa_graphics.cfg", s_cfg_backup.gfx_existed, s_cfg_backup.gfx_bytes);
            restore_fn("swa_controls.cfg", s_cfg_backup.ctrl_existed, s_cfg_backup.ctrl_bytes);
        };
        s_cfg_backup.gfx_bytes = read_opt_file("swa_graphics.cfg", s_cfg_backup.gfx_existed);
        s_cfg_backup.ctrl_bytes = read_opt_file("swa_controls.cfg", s_cfg_backup.ctrl_existed);
        s_cfg_backup.armed.store(true, std::memory_order_release);
        static void (*s_restore_ptr)() noexcept = restore_all_backups;
        auto sig_restore_handler = +[](int sig) {
            if (s_restore_ptr) s_restore_ptr();
            std::signal(sig, SIG_DFL);
            std::raise(sig);
        };
#ifndef _WIN32
        struct sigaction prev_abrt {}, prev_term {}, prev_int {}, sa {};
        sa.sa_handler = sig_restore_handler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESETHAND;
        sigaction(SIGABRT, &sa, &prev_abrt);
        sigaction(SIGTERM, &sa, &prev_term);
        sigaction(SIGINT, &sa, &prev_int);
#else
        auto prev_abrt = std::signal(SIGABRT, sig_restore_handler);
        auto prev_term = std::signal(SIGTERM, sig_restore_handler);
        auto prev_int = std::signal(SIGINT, sig_restore_handler);
#endif
        struct CfgRestorer {
            void (*restore_fn)() noexcept;
#ifndef _WIN32
            struct sigaction pa, pt, pi;
#else
            void (*pa)(int);
            void (*pt)(int);
            void (*pi)(int);
#endif
            ~CfgRestorer() {
                restore_fn();
#ifndef _WIN32
                sigaction(SIGABRT, &pa, nullptr);
                sigaction(SIGTERM, &pt, nullptr);
                sigaction(SIGINT, &pi, nullptr);
#else
                std::signal(SIGABRT, pa);
                std::signal(SIGTERM, pt);
                std::signal(SIGINT, pi);
#endif
            }
        } cfg_guard{restore_all_backups, prev_abrt, prev_term, prev_int};
        const bool gfx_existed = s_cfg_backup.gfx_existed;

        // 1) GfxConfig presets 0..7 & Preset 6 exact match
        static_assert(swa::gfx::kPresetCount == 9);
        static_assert(swa::gfx::kCustomPreset == 8);
        const auto& opts = swa::gfx::options();
        auto find_opt = [&](const char* key) -> const swa::gfx::OptionDesc& {
            for (const auto& o : opts) {
                if (std::string(o.key) == key) return o;
            }
            assert(false && "Missing expected GfxConfig OptionDesc key");
            return opts.front();
        };

        // Verify Preset 6 ("Unleashed Next-Gen") matches default GfxConfig & swa_graphics.cfg graphics values
        swa::gfx::GfxConfig p6_def;
        swa::gfx::GfxConfig p6_applied;
        p6_applied.aspect_ratio = 0;
        p6_applied.fullscreen = 0;
        p6_applied.vsync = 0;
        p6_applied.show_fps = 2;
        p6_applied.werehog_battle_music = 1;
        p6_applied.skip_cutscenes = 2;
        p6_applied.controller_icons = 2;
        p6_applied.rumble_strength = 45;
        p6_applied.vol_master = 80;
        p6_applied.vol_music = 70;
        p6_applied.vol_sfx = 60;
        p6_applied.discord_rpc = 0;
        swa::gfx::apply_preset(p6_applied, 6);
        assert(p6_applied.preset == 6);
        assert(p6_applied.fog == 1 && p6_applied.lines_points == 1 && p6_applied.mipmaps == 2);
        assert(p6_applied.indirect == 1 && p6_applied.cull == 0 && p6_applied.near_clip == 0);
        assert(p6_applied.efb_scale == 3 && p6_applied.msaa == 2 && p6_applied.anisotropy == 4);
        assert(p6_applied.fxaa == 0 && p6_applied.upscaler == 0 && p6_applied.aa_mode == 2);
        assert(p6_applied.frame_gen == 1 && p6_applied.low_latency == 1 && p6_applied.drs == 0);
        assert(p6_applied.hud_separate == 1 && p6_applied.bump_mapping == 0 && p6_applied.bump_strength == 40);
        assert(p6_applied.ui_upscale == 2 && p6_applied.hd_textures == 1 && p6_applied.sharpness == 35);
        assert(p6_applied.hdr_pipeline == 0 && p6_applied.auto_exposure == 0 && p6_applied.bloom == 0);
        assert(p6_applied.bloom_strength == 60 && p6_applied.bloom_threshold == 70 && p6_applied.ssao == 1);
        assert(p6_applied.ssao_strength == 60 && p6_applied.contact_shadows == 0 && p6_applied.ssgi == 0);
        assert(p6_applied.ssgi_strength == 60 && p6_applied.rim_light == 0 && p6_applied.rim_light_strength == 50);
        assert(p6_applied.motion_blur == 0 && p6_applied.motion_blur_strength == 50 && p6_applied.dof == 0);
        assert(p6_applied.god_rays == 0 && p6_applied.ssr == 0 && p6_applied.hd_water == 0 && p6_applied.hd_grade == 0);
        assert(p6_applied.atmos_fog == 0 && p6_applied.atmos_fog_strength == 40 && p6_applied.lens_flare == 0);
        assert(p6_applied.chroma_aberration == 0 && p6_applied.radial_blur == 0 && p6_applied.tonemap == 0);
        assert(p6_applied.exposure == 100 && p6_applied.gamma == 100 && p6_applied.saturation == 100);
        // Preserved user display/gameplay/audio fields
        assert(p6_applied.aspect_ratio == 0 && p6_applied.fullscreen == 0 && p6_applied.vsync == 0);
        assert(p6_applied.show_fps == 2 && p6_applied.werehog_battle_music == 1 && p6_applied.skip_cutscenes == 2);
        assert(p6_applied.controller_icons == 2 && p6_applied.rumble_strength == 45);
        assert(p6_applied.vol_master == 80 && p6_applied.vol_music == 70 && p6_applied.vol_sfx == 60 && p6_applied.discord_rpc == 0);
        for (const auto& o : opts) {
            if (o.field == &swa::gfx::GfxConfig::aspect_ratio || o.field == &swa::gfx::GfxConfig::fullscreen ||
                o.field == &swa::gfx::GfxConfig::vsync || o.field == &swa::gfx::GfxConfig::show_fps) {
                continue;  // display preferences preserved by apply_preset()
            }
            if (o.tab == swa::gfx::kTabGx || o.tab == swa::gfx::kTabHd || o.tab == swa::gfx::kTabPost) {
                assert(p6_applied.*o.field == p6_def.*o.field);
            }
        }

        // Verify Presets 0..5 exact values (including Preset 4 "Original (SD)")
        swa::gfx::GfxConfig p0, p1, p2, p3, p4, p5, p7, p8_noop;
        swa::gfx::apply_preset(p0, 0);
        assert(p0.preset == 0 && p0.fog == 1 && p0.lines_points == 1 && p0.mipmaps == 2 && p0.cull == 0 && p0.near_clip == 0 && p0.indirect == 1);
        assert(p0.efb_scale == 3 && p0.msaa == 2 && p0.anisotropy == 4 && p0.fxaa == 0 && p0.upscaler == 0 && p0.aa_mode == 2);
        assert(p0.frame_gen == 0 && p0.low_latency == 1 && p0.drs == 0 && p0.hud_separate == 0 && p0.bump_mapping == 0 && p0.ui_upscale == 1 && p0.hd_textures == 1);
        assert(p0.hdr_pipeline == 0 && p0.auto_exposure == 0 && p0.sharpness == 20 && p0.bloom == 0 && p0.ssao == 1 && p0.ssao_strength == 60);
        assert(p0.contact_shadows == 0 && p0.ssgi == 0 && p0.rim_light == 0 && p0.motion_blur == 0 && p0.dof == 0 && p0.god_rays == 0);
        assert(p0.ssr == 0 && p0.hd_water == 0 && p0.hd_grade == 0 && p0.atmos_fog == 0 && p0.lens_flare == 0 && p0.chroma_aberration == 0);
        assert(p0.radial_blur == 0 && p0.tonemap == 0 && p0.exposure == 100 && p0.gamma == 100 && p0.saturation == 100);
        swa::gfx::apply_preset(p1, 1);
        assert(p1.preset == 1 && p1.efb_scale == 2 && p1.msaa == 0 && p1.upscaler == 1 && p1.aa_mode == 1 && p1.fxaa == 1 && p1.drs == 1);
        assert(p1.tex_filter_3d == 0 && p1.ssao == 0 && p1.sharpness == 40 && p1.hdr_pipeline == 0 && p1.bloom == 0 && p1.ssr == 0);
        swa::gfx::apply_preset(p2, 2);
        assert(p2.preset == 2 && p2.efb_scale == 3 && p2.msaa == 1 && p2.upscaler == 0 && p2.aa_mode == 2 && p2.fxaa == 0 && p2.tex_filter_3d == 0);
        assert(p2.hdr_pipeline == 1 && p2.auto_exposure == 0 && p2.ssao == 1 && p2.ssgi == 0 && p2.rim_light == 0 && p2.sharpness == 25);
        swa::gfx::apply_preset(p3, 3);
        assert(p3.preset == 3 && p3.efb_scale == 4 && p3.msaa == 3 && p3.aa_mode == 4 && p3.fxaa == 0 && p3.ui_upscale == 2);
        assert(p3.bump_mapping == 1 && p3.bump_strength == 60 && p3.hdr_pipeline == 1 && p3.bloom == 1 && p3.bloom_strength == 35 && p3.bloom_threshold == 82);
        assert(p3.ssao == 1 && p3.contact_shadows == 1 && p3.ssgi == 1 && p3.ssgi_strength == 40 && p3.rim_light == 1 && p3.rim_light_strength == 35);
        assert(p3.motion_blur == 1 && p3.god_rays == 1 && p3.god_rays_strength == 30 && p3.ssr == 0 && p3.hd_water == 0 && p3.hd_grade == 3 && p3.atmos_fog == 1 && p3.sharpness == 35);
        swa::gfx::apply_preset(p4, 4);
        assert(p4.preset == 4 && p4.fog == 2 && p4.mipmaps == 1 && p4.efb_scale == 1 && p4.msaa == 0 && p4.anisotropy == 0 && p4.aa_mode == 0 && p4.fxaa == 0);
        assert(p4.low_latency == 0 && p4.ui_upscale == 0 && p4.tex_filter_3d == 0 && p4.sharpness == 0 && p4.hdr_pipeline == 0 && p4.ssao == 0 && p4.tonemap == 0);
        swa::gfx::apply_preset(p5, 5);
        assert(p5.preset == 5 && p5.efb_scale == 3 && p5.msaa == 2 && p5.anisotropy == 4 && p5.aa_mode == 2 && p5.fxaa == 0 && p5.ui_upscale == 1);
        assert(p5.ssao == 1 && p5.ssao_strength == 60 && p5.hdr_pipeline == 0 && p5.bloom == 0 && p5.ssr == 0 && p5.sharpness == 20);
        swa::gfx::apply_preset(p7, 7);
        assert(p7.preset == 7 && p7.fog == 1 && p7.efb_scale == 3 && p7.msaa == 2 && p7.anisotropy == 4 && p7.upscaler == 0 && p7.aa_mode == 2);
        assert(p7.frame_gen == 1 && p7.low_latency == 1 && p7.drs == 0 && p7.hud_separate == 1 && p7.bump_mapping == 0 && p7.tex_filter_3d == 0);
        assert(p7.ui_upscale == 2 && p7.hd_textures == 1 && p7.sharpness == 25 && p7.hdr_pipeline == 1 && p7.auto_exposure == 0);
        assert(p7.bloom == 1 && p7.bloom_strength == 35 && p7.bloom_threshold == 82 && p7.ssao == 1 && p7.ssao_strength == 55);
        assert(p7.contact_shadows == 0 && p7.ssgi == 0 && p7.rim_light == 0 && p7.god_rays == 0);
        assert(p7.ssr == 0 && p7.hd_water == 0 && p7.hd_grade == 3 && p7.atmos_fog == 0 && p7.tonemap == 1);
        p8_noop = p6_applied;
        swa::gfx::apply_preset(p8_noop, swa::gfx::kCustomPreset);
        assert(p8_noop.preset == 6 && p8_noop.bloom_strength == p6_applied.bloom_strength);

        // Verify save/load round-trip via gfx::set & swa_graphics.cfg parsing
        const auto& preset_opt = find_opt("preset");
        const auto& fxaa_opt = find_opt("fxaa");
        const auto& aa_mode_opt = find_opt("aa_mode");
        const auto& bloom_str_opt = find_opt("bloom_strength");
        const auto& vol_m_opt = find_opt("vol_master");
        const auto& vol_mu_opt = find_opt("vol_music");
        const auto& vol_s_opt = find_opt("vol_sfx");
        auto parse_cfg_file = [](const char* path) {
            std::unordered_map<std::string, int> kv;
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line)) {
                const size_t h = line.find('#');
                if (h != std::string::npos) line.resize(h);
                const size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                auto trim = [](std::string s) {
                    size_t a = 0;
                    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
                    size_t b = s.size();
                    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
                    return s.substr(a, b - a);
                };
                const std::string k = trim(line.substr(0, eq));
                const std::string v = trim(line.substr(eq + 1));
                if (!k.empty() && !v.empty()) kv[k] = std::stoi(v);
            }
            return kv;
        };
        if (gfx_existed && !swa::gfx::locked(preset_opt)) {
            const auto disk_orig = parse_cfg_file("swa_graphics.cfg");
            const swa::gfx::GfxConfig initial_cfg = swa::gfx::get();
            for (const auto& o : opts) {
                auto it = disk_orig.find(o.key);
                if (it != disk_orig.end() && !swa::gfx::locked(o)) {
                    assert(initial_cfg.*o.field == it->second);
                }
            }
        }
        for (int p = 0; p < swa::gfx::kCustomPreset; ++p) {
            swa::gfx::set(preset_opt, p);
            const swa::gfx::GfxConfig cur = swa::gfx::get();
            assert(cur.preset == p);
            const auto saved = parse_cfg_file("swa_graphics.cfg");
            assert(saved.at("preset") == p);
            for (const auto& o : opts) {
                assert(saved.at(o.key) == cur.*o.field);
            }
        }
        // Modifying a graphics option switches preset to 7 (kCustomPreset) & explicit preset=7 round-trips
        if (!swa::gfx::locked(bloom_str_opt)) {
            swa::gfx::set(bloom_str_opt, 80);
            assert(swa::gfx::get().preset == swa::gfx::kCustomPreset);
            assert(swa::gfx::get().bloom_strength == 80);
            const auto saved = parse_cfg_file("swa_graphics.cfg");
            assert(saved.at("preset") == swa::gfx::kCustomPreset);
            assert(saved.at("bloom_strength") == 80);
        }
        swa::gfx::set(preset_opt, 0);
        swa::gfx::set(preset_opt, swa::gfx::kCustomPreset);
        assert(swa::gfx::get().preset == swa::gfx::kCustomPreset);
        assert(parse_cfg_file("swa_graphics.cfg").at("preset") == swa::gfx::kCustomPreset);
        // Verify fxaa <-> aa_mode sync contract (SPEC §4.1)
        if (!swa::gfx::locked(fxaa_opt) && !swa::gfx::locked(aa_mode_opt)) {
            swa::gfx::set(aa_mode_opt, 0);
            assert(swa::gfx::get().fxaa == 0);
            swa::gfx::set(fxaa_opt, 1);
            assert(swa::gfx::get().aa_mode == 1);
            swa::gfx::set(fxaa_opt, 0);
            assert(swa::gfx::get().aa_mode == 0);
            swa::gfx::set(aa_mode_opt, 1);
            assert(swa::gfx::get().fxaa == 1);
            swa::gfx::set(aa_mode_opt, 3);  // TAA leaves fxaa untouched
            assert(swa::gfx::get().aa_mode == 3 && swa::gfx::get().fxaa == 1);
        }
        // Verify reset_defaults() restores Preset 6 & default volumes
        swa::gfx::reset_defaults();
        if (!swa::gfx::locked(preset_opt)) assert(swa::gfx::get().preset == 6);
        if (!swa::gfx::locked(bloom_str_opt)) assert(swa::gfx::get().bloom_strength == 60);
        if (!swa::gfx::locked(vol_m_opt)) assert(swa::gfx::vol_master_atomic() == 100);
        if (!swa::gfx::locked(vol_mu_opt)) assert(swa::gfx::vol_music_atomic() == 100);
        if (!swa::gfx::locked(vol_s_opt)) assert(swa::gfx::vol_sfx_atomic() == 100);
        // Lock-free atomic audio volume getters match GfxConfig
        assert(swa::gfx::vol_master_atomic() == swa::gfx::get().vol_master);
        assert(swa::gfx::vol_music_atomic() == swa::gfx::get().vol_music);
        assert(swa::gfx::vol_sfx_atomic() == swa::gfx::get().vol_sfx);
        if (!swa::gfx::locked(vol_m_opt) && !swa::gfx::locked(vol_mu_opt) && !swa::gfx::locked(vol_s_opt)) {
            swa::gfx::set(vol_m_opt, 65);
            swa::gfx::set(vol_mu_opt, 55);
            swa::gfx::set(vol_s_opt, 75);
            assert(swa::gfx::vol_master_atomic() == 65);
            assert(swa::gfx::vol_music_atomic() == 55);
            assert(swa::gfx::vol_sfx_atomic() == 75);
        }

        // 2) 6-language translation completeness, codepoint coverage, and zero banned Wii strings
        const auto& cps = swa::ui::text_codepoints();
        const std::unordered_set<uint32_t> cp_set(cps.begin(), cps.end());
        const std::unordered_set<std::string> non_en_cognates = {
            "HD", "2x", "4x", "8x", "16x", "4:3", "16:9", "AMD FSR 1.0", "SMAA", "TAA", "TAA + SMAA",
            "ACES", "Xbox", "PlayStation", "MSAA", "FXAA", "Discord Rich Presence",
            "V-Sync", "Auto", "Ultra HD", "Original (SD)", "Unleashed Best", "Unleashed Next-Gen",
            "Performance", "Gameplay", "Mipmaps", "Bloom", "Motion Blur", "Gamma", "Saturation",
            "Boost", "Drift", "Pause"};
        const char* const kBannedWii[] = {
            "Wii", "Wiimote", "Wii Remote", "Nunchuk", "Classic Controller", "GameCube",
            "Télécommande Wii", "Fernbedienung", "Mando de Wii", "リモコン", "ヌンチャク"};
        auto assert_no_wii = [&](const char* s) {
            if (!s) return;
            std::string str(s);
            for (const char* ok_title : {"Sonic Unleashed (Wii) Recompiled", "Sonic Unleashed Wii Recompiled"}) {
                const size_t len = std::strlen(ok_title);
                for (size_t pos = str.find(ok_title); pos != std::string::npos; pos = str.find(ok_title, pos)) {
                    str.erase(pos, len);
                }
            }
            for (const char* banned : kBannedWii) {
                assert(str.find(banned) == std::string::npos);
            }
        };
        auto check_all_langs = [&](const char* en_str, bool force_non_en_diff = false) {
            assert(en_str != nullptr && en_str[0] != '\0');
            assert_no_wii(en_str);
            static const int kLangBytes[6] = {0, 1, 3, 4, 5, 6};  // ja, en, fr, de, es, it
            for (int lb : kLangBytes) {
                swa::ui::note_game_language(lb);
                const char* tr_s = swa::ui::tr(en_str);
                assert(tr_s != nullptr && tr_s[0] != '\0');
                assert_no_wii(tr_s);
                if (lb != 1 && (force_non_en_diff || non_en_cognates.find(en_str) == non_en_cognates.end())) {
                    assert(std::string(tr_s) != std::string(en_str));
                }
                for (const unsigned char* p = reinterpret_cast<const unsigned char*>(tr_s); *p;) {
                    uint32_t c = *p++;
                    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
                    c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
                    for (; extra > 0 && (*p & 0xC0) == 0x80; --extra) c = c << 6 | (*p++ & 0x3F);
                    assert(cp_set.count(c) > 0);
                }
            }
        };
        for (int t = 0; t < swa::gfx::kTabCount; ++t) {
            check_all_langs(swa::gfx::tab_name(t));
        }
        for (const auto& o : opts) {
            assert_no_wii(o.key);
            check_all_langs(o.label);
            check_all_langs(o.help, /*force_non_en_diff=*/true);
            if (o.names) {
                for (int v = o.min; v <= o.max; ++v) {
                    check_all_langs(o.names[v - o.min]);
                }
            }
        }
        for (const char* ui_str : {
                 "Graphics Settings", "Controller Settings", "Category", "Select", "Accept", "Back",
                 "Day (Sonic)", "Night (Werehog)", "Overridden by AA Mode",
                 "Forced by an SWA_ environment variable.", "Press any key or button...",
                 "Press again to confirm.", "Photo Mode (F2)", "Xbox Controller", "PlayStation Controller",
                 "Restores default keyboard and controller bindings.",
                 "Restores every graphics setting to its default."}) {
            check_all_langs(ui_str, /*force_non_en_diff=*/true);
        }
        for (auto prof : {swa::input::Profile::kDay, swa::input::Profile::kNight}) {
            for (int a = 0; a < swa::input::kActCount; ++a) {
                check_all_langs(swa::input::action_label(prof, a));
            }
        }
        for (int b = -2; b <= 14; ++b) {
            assert_no_wii(swa::input::pad_btn_name(b, swa::gxgl::PadType::Xbox));
            assert_no_wii(swa::input::pad_btn_name(b, swa::gxgl::PadType::PlayStation));
        }
        for (int sc = 0; sc <= 240; ++sc) {
            assert_no_wii(swa::input::scancode_name(sc));
        }
        swa::ui::note_game_language(1);  // restore English

        // 3) Day & Night input_remap separation, conflict-free defaults & swa_controls.cfg persistence
        swa::input::reset_defaults();
        assert(std::string(swa::input::action_label(swa::input::Profile::kDay, swa::input::kActBoost)) !=
               std::string(swa::input::action_label(swa::input::Profile::kNight, swa::input::kActBoost)));
        assert(swa::input::key_code(swa::input::Profile::kDay, swa::input::kActBoost) !=
               swa::input::key_code(swa::input::Profile::kNight, swa::input::kActBoost));
        assert(swa::input::key_code(swa::input::Profile::kDay, swa::input::kActBoost) !=
               swa::input::key_code(swa::input::Profile::kDay, swa::input::kActDriftL));
        assert(swa::input::pad_code(swa::input::Profile::kDay, swa::input::kActBoost) !=
               swa::input::pad_code(swa::input::Profile::kDay, swa::input::kActDriftL));
        assert(swa::input::pad_code(swa::input::Profile::kDay, swa::input::kActBoost) !=
               swa::input::pad_code(swa::input::Profile::kDay, swa::input::kActDriftR));
        {
            std::set<int> day_pads, night_pads, day_keys, night_keys;
            for (int a = 0; a < swa::input::kActCount; ++a) {
                assert(day_pads.insert(swa::input::pad_code(swa::input::Profile::kDay, a)).second);
                assert(night_pads.insert(swa::input::pad_code(swa::input::Profile::kNight, a)).second);
                if (a != swa::input::kActDriftR) {  // DriftL & DriftR intentionally share F on keyboard
                    assert(day_keys.insert(swa::input::key_code(swa::input::Profile::kDay, a)).second);
                }
                assert(night_keys.insert(swa::input::key_code(swa::input::Profile::kNight, a)).second);
            }
        }
        // Independent Day/Night mutation, profile-scoped reset, and [Day]/[Night] persistence in swa_controls.cfg
        swa::input::set_key(swa::input::Profile::kDay, swa::input::kActBoost, 19);    // P
        swa::input::set_pad(swa::input::Profile::kDay, swa::input::kActBoost, 10);    // RB
        swa::input::set_key(swa::input::Profile::kNight, swa::input::kActBoost, 18);  // O
        swa::input::set_pad(swa::input::Profile::kNight, swa::input::kActBoost, 9);   // LB
        assert(swa::input::key_code(swa::input::Profile::kDay, swa::input::kActBoost) == 19);
        assert(swa::input::pad_code(swa::input::Profile::kDay, swa::input::kActBoost) == 10);
        assert(swa::input::key_code(swa::input::Profile::kNight, swa::input::kActBoost) == 18);
        assert(swa::input::pad_code(swa::input::Profile::kNight, swa::input::kActBoost) == 9);
        {
            std::ifstream cf("swa_controls.cfg");
            const std::string ctxt((std::istreambuf_iterator<char>(cf)), std::istreambuf_iterator<char>());
            assert_no_wii(ctxt.c_str());
            const size_t day_pos = ctxt.find("[Day]");
            const size_t night_pos = ctxt.find("[Night]");
            assert(day_pos != std::string::npos && night_pos != std::string::npos && day_pos < night_pos);
            assert(ctxt.find("key_2=19", day_pos) < night_pos);
            assert(ctxt.find("pad_2=10", day_pos) < night_pos);
            assert(ctxt.find("key_2=18", night_pos) != std::string::npos);
            assert(ctxt.find("pad_2=9", night_pos) != std::string::npos);
        }
        swa::input::reset_defaults(swa::input::Profile::kDay);
        assert(swa::input::key_code(swa::input::Profile::kDay, swa::input::kActBoost) == 225);
        assert(swa::input::key_code(swa::input::Profile::kNight, swa::input::kActBoost) == 18);
        swa::input::reset_defaults(swa::input::Profile::kNight);
        assert(swa::input::key_code(swa::input::Profile::kNight, swa::input::kActBoost) == 13);

        std::cout << "[Recomp Test] All unit & regression assertions PASSED.\n";
        return 0;
    }

    // Test 4: Trace lifted __start (0x8000403C)
    swa::gx::init(mem);
    std::cout << "\n[Recomp Trace] Executing lifted __start (0x8000403C):\n";
    ctx.r[1] = 0x817FF000u;
    try {
        swa::swa_call(ctx, mem, entry_point);
    } catch (const std::exception& e) {
        std::cout << "  [Stopped at unmapped access] " << e.what() << " (ctr=0x" << std::hex << ctx.ctr << " lr=0x" << ctx.lr
                  << " r3=0x" << ctx.r[3] << " sp=0x" << ctx.r[1];
        uint32_t sp = ctx.r[1];
        for (int i = 0; i < 8 && mem.translate(sp, 8); ++i) {
            const uint32_t next_sp = mem.read32(sp);
            if (next_sp <= sp || !mem.translate(next_sp, 8)) break;
            std::cout << " <- 0x" << mem.read32(next_sp + 4u);
            sp = next_sp;
        }
        std::cout << std::dec << ")\n" << std::flush;
        swa::log::flush();
        std::_Exit(1);
    }

    swa::log::flush();
    return 0;
}
