#include "dol_loader.hpp"
#include "dvd_hle.hpp"
#include "generated/recomp_funcs.hpp"
#include "gx.hpp"
#include "installer.hpp"
#include "ios_hle.hpp"
#include "logger.hpp"
#include "memory.hpp"
#include "ppc_context.hpp"
#include "rso_loader.hpp"
#include "sdk_hle.hpp"
#include "ui_game_assets.hpp"

#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <iomanip>
#include <iostream>
#include <string>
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
