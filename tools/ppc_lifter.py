#!/usr/bin/env python3
"""
PowerPC (Broadway/Gekko) -> C++20 static recompiler / lifter prototype
for Sonic Unleashed Wii (main.dol).
"""

import csv
import struct
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parent.parent
DOL_PATH = BASE_DIR / "extracted" / "DATA" / "sys" / "main.dol"
SEL_CSV = BASE_DIR / "analysis" / "sel_exports.csv"
GEN_DIR = BASE_DIR / "src" / "generated"


def sign_ext(val: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (val & (sign - 1)) - (val & sign)


def u32(val: int) -> int:
    return val & 0xFFFFFFFF


class DolImage:
    def __init__(self, path: Path):
        data = path.read_bytes()
        text_offs = struct.unpack(">7I", data[0x00:0x1C])
        text_addrs = struct.unpack(">7I", data[0x48:0x64])
        text_sizes = struct.unpack(">7I", data[0x90:0xAC])
        data_offs = struct.unpack(">11I", data[0x1C:0x48])
        data_addrs = struct.unpack(">11I", data[0x64:0x90])
        data_sizes = struct.unpack(">11I", data[0xAC:0xD8])
        self.entry = struct.unpack(">I", data[0xE0:0xE4])[0]
        self.sections = []
        for i in range(7):
            if text_sizes[i]:
                self.sections.append((text_offs[i], text_addrs[i], text_sizes[i]))
        self.data_sections = []
        for i in range(11):
            if data_sizes[i]:
                self.data_sections.append((data_offs[i], data_addrs[i], data_sizes[i]))
        self.data = data

    def in_text(self, vaddr: int) -> bool:
        return any(va <= vaddr < va + sz for _, va, sz in self.sections)

    def read_data32(self, vaddr: int):
        for foff, va, sz in self.data_sections:
            if va <= vaddr < va + sz and vaddr + 4 <= va + sz:
                off = foff + (vaddr - va)
                return struct.unpack(">I", self.data[off : off + 4])[0]
        return None

    def read32(self, vaddr: int) -> int:
        for foff, va, sz in self.sections:
            if va <= vaddr < va + sz:
                off = foff + (vaddr - va)
                return struct.unpack(">I", self.data[off : off + 4])[0]
        raise ValueError(f"Address 0x{vaddr:08X} not in TEXT")


def load_symbols() -> dict[int, str]:
    syms = {
        0x8000403C: "__start",
        0x80004338: "memcpy",
        0x8000443C: "memset",
    }
    if SEL_CSV.exists():
        with SEL_CSV.open(encoding="utf-8") as f:
            for row in csv.DictReader(f):
                va = int(row["vaddr"], 16)
                if va and va not in syms:
                    syms[va] = row["mangled"]
    return syms


def discover_function_insns(dol: DolImage, start_addr: int, max_insns: int = 65536):
    """CFG walk inside a single function to discover all reachable instructions, branch targets, and jump tables."""
    visited = set()
    labels = set()
    callees = set()
    jtables = {}  # bctr_pc -> list of local case target addresses
    lis_vals = {}
    ea_hist = []  # lis+addi data addresses, oldest first
    cmp_bound = None
    queue = [start_addr]

    while queue and len(visited) < max_insns:
        pc = queue.pop(0)
        while pc not in visited and len(visited) < max_insns:
            if not dol.in_text(pc):
                break
            insn = dol.read32(pc)
            visited.add(pc)
            op = (insn >> 26) & 0x3F
            rd = (insn >> 21) & 0x1F
            ra = (insn >> 16) & 0x1F

            if op == 15 and ra == 0:  # lis
                lis_vals[rd] = u32(sign_ext(insn & 0xFFFF, 16) << 16)
            elif op == 14 and ra in lis_vals:  # addi after lis
                daddr = u32(lis_vals[ra] + sign_ext(insn & 0xFFFF, 16))
                lis_vals[f"ea_{rd}"] = daddr
                ea_hist.append(daddr)
            if op == 10 and ((insn >> 21) & 1) == 0:  # cmplwi: bound of a following jump table
                cmp_bound = insn & 0xFFFF

            if op == 18:  # b / bl / ba / bla
                aa = (insn >> 1) & 1
                lk = insn & 1
                li = sign_ext((insn >> 2) & 0xFFFFFF, 24) << 2
                target = u32(li if aa else pc + li)
                if lk:
                    callees.add(target)
                    pc += 4
                    continue
                else:
                    # Unconditional branch: if it looks like a tail call outside local range, stop
                    if abs(target - start_addr) > 0x2000:
                        callees.add(target)
                        break
                    labels.add(target)
                    queue.append(target)
                    break

            if op == 16:  # bc
                aa = (insn >> 1) & 1
                lk = insn & 1
                bd = sign_ext((insn >> 2) & 0x3FFF, 14) << 2
                target = u32(bd if aa else pc + bd)
                if not lk:
                    labels.add(target)
                    queue.append(target)
                pc += 4
                continue

            if op == 19:
                xop = (insn >> 1) & 0x3FF
                if xop == 16:  # bclr / blr
                    bo = (insn >> 21) & 0x1F
                    if (bo & 0x14) == 0x14 and (insn & 1) == 0:
                        break  # unconditional blr
                elif xop == 528:  # bcctr / bctr
                    bo = (insn >> 21) & 0x1F
                    if (bo & 0x14) == 0x14 and (insn & 1) == 0:
                        # Check recent lis+addi DATA addresses for a local switch jump table
                        cases = []
                        limit = cmp_bound + 1 if cmp_bound is not None and cmp_bound < 1024 else 1024
                        for daddr in reversed(ea_hist):  # the table address is the most recent one
                            cand = []
                            for idx in range(limit):
                                w = dol.read_data32(daddr + idx * 4)
                                if w is None or not dol.in_text(w) or (w & 3) != 0 or abs(w - start_addr) > 0x4000:
                                    break
                                cand.append(w)
                            if len(cand) >= 2:
                                cases = cand
                                break
                        if cases:
                            jtables[pc] = sorted(set(cases))
                            for c in cases:
                                labels.add(c)
                                if c not in visited:
                                    queue.append(c)
                        break  # unconditional bctr (tail/jump table)

            pc += 4

    return sorted(visited), labels, callees, jtables


def cr_cond_expr(bo: int, bi: int) -> str:
    cr_idx = bi >> 2
    bit = bi & 3  # 0=LT, 1=GT, 2=EQ, 3=SO
    mask = 1 << (3 - bit)
    cond = f"(ctx.cr[{cr_idx}] & {mask})"
    # bo bit 3 (0x08): 1 = branch if bit set, 0 = branch if bit clear
    branch_if_set = (bo & 0x08) != 0
    if (bo & 0x10) == 0:
        # CR test active
        cr_test = cond if branch_if_set else f"!{cond}"
    else:
        cr_test = "true"

    if (bo & 0x04) == 0:
        # Decrement CTR and test
        ctr_test = "(--ctx.ctr == 0)" if (bo & 0x02) else "(--ctx.ctr != 0)"
        if cr_test == "true":
            return ctr_test
        return f"({ctr_test} && {cr_test})"
    return cr_test


# Floating-point arithmetic that writes frD: (primary opcode, extended-opcode test)
def _fp_arith_dest(insn: int):
    op = insn >> 26
    xo5 = (insn >> 1) & 0x1F
    xo10 = (insn >> 1) & 0x3FF
    if op == 59 and xo5 in (18, 20, 21, 22, 24, 25, 28, 29, 30, 31):
        return (insn >> 21) & 31
    if op == 63 and (xo5 in (18, 20, 21, 22, 23, 25, 26, 28, 29, 30, 31) or xo10 == 12):
        return (insn >> 21) & 31
    if op == 4 and xo5 in (10, 11, 12, 13, 14, 15, 18, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31):
        return (insn >> 21) & 31
    return None


def lift_instruction(pc: int, insn: int, labels: set[int], func_start: int, jtable_cases=None) -> tuple[str, list[int]]:
    """Lifts one instruction; FP arithmetic is followed by a NaN-origin check (SWA_FCHK)."""
    stmt, callees = _lift_instruction_impl(pc, insn, labels, func_start, jtable_cases)
    rd = _fp_arith_dest(insn)
    if rd is not None and "TODO" not in stmt:
        where = f"0x{pc:08X}u" if pc >= 0x80000000 else f"g_rso_base + 0x{pc:X}u"
        stmt += f" SWA_FCHK({where}, {rd});"
    return stmt, callees


def _lift_instruction_impl(pc: int, insn: int, labels: set[int], func_start: int, jtable_cases=None) -> tuple[str, list[int]]:
    """Returns (C++ statement, extra_callees)."""
    op = (insn >> 26) & 0x3F
    rd = (insn >> 21) & 0x1F
    ra = (insn >> 16) & 0x1F
    rb = (insn >> 11) & 0x1F
    simm = sign_ext(insn & 0xFFFF, 16)
    uimm = insn & 0xFFFF
    rc = insn & 1
    extra_callees = []

    def ra_or_zero():
        return "0u" if ra == 0 else f"ctx.r[{ra}]"

    if op == 17:  # sc (syscall)
        return "/* sc (syscall) */", extra_callees

    # Branch instructions
    if op == 18:
        aa = (insn >> 1) & 1
        lk = insn & 1
        li = sign_ext((insn >> 2) & 0xFFFFFF, 24) << 2
        target = u32(li if aa else pc + li)
        if lk:
            extra_callees.append(target)
            return f"ctx.lr = 0x{pc + 4:08X}u; swa_call(ctx, mem, 0x{target:08X}u);", extra_callees
        if target in labels:
            return f"goto L_{target:08X};", extra_callees
        extra_callees.append(target)
        return f"swa_call(ctx, mem, 0x{target:08X}u); return; // tail call", extra_callees

    if op == 16:  # bc
        bo = rd
        bi = ra
        aa = (insn >> 1) & 1
        lk = insn & 1
        bd = sign_ext((insn >> 2) & 0x3FFF, 14) << 2
        target = u32(bd if aa else pc + bd)
        cond = cr_cond_expr(bo, bi)
        if lk:
            extra_callees.append(target)
            return f"if ({cond}) {{ ctx.lr = 0x{pc + 4:08X}u; swa_call(ctx, mem, 0x{target:08X}u); }}", extra_callees
        if target in labels:
            return f"if ({cond}) goto L_{target:08X};", extra_callees
        extra_callees.append(target)
        return f"if ({cond}) {{ swa_call(ctx, mem, 0x{target:08X}u); return; }}", extra_callees

    if op == 19:
        xop = (insn >> 1) & 0x3FF
        if xop == 16:  # bclr
            bo = rd
            bi = ra
            if (bo & 0x14) == 0x14 and (insn & 1) == 0:
                return "return;", extra_callees
            cond = cr_cond_expr(bo, bi)
            return f"if ({cond}) return;", extra_callees
        if xop == 528:  # bcctr
            bo = rd
            bi = ra
            lk = insn & 1
            if (bo & 0x14) == 0x14:
                if lk:
                    return f"ctx.lr = 0x{pc + 4:08X}u; swa_call(ctx, mem, ctx.ctr);", extra_callees
                if jtable_cases:
                    cases_str = " ".join(f"case 0x{c:08X}u: goto L_{c:08X};" for c in jtable_cases if c in labels)
                    return f"switch (ctx.ctr) {{ {cases_str} default: swa_call(ctx, mem, ctx.ctr); return; }}", extra_callees
                return "swa_call(ctx, mem, ctx.ctr); return;", extra_callees
            cond = cr_cond_expr(bo, bi)
            if lk:
                return f"if ({cond}) {{ ctx.lr = 0x{pc + 4:08X}u; swa_call(ctx, mem, ctx.ctr); }}", extra_callees
            return f"if ({cond}) {{ swa_call(ctx, mem, ctx.ctr); return; }}", extra_callees
        if xop == 50:  # rfi
            return "return; /* rfi */", extra_callees
        if xop == 150:  # isync
            return "/* isync */", extra_callees
        if xop in (193, 257, 289, 33, 449, 129, 225, 417):  # crxor, crand, creqv, crnor, cror, crandc, crnand, crorc
            bD = rd
            bA = ra
            bB = rb
            getA = f"((ctx.cr[{bA >> 2}] >> {3 - (bA & 3)}) & 1u)"
            getB = f"((ctx.cr[{bB >> 2}] >> {3 - (bB & 3)}) & 1u)"
            if xop == 193 and bD == bA and bA == bB:
                return f"ctx.cr[{bD >> 2}] &= ~uint8_t({1 << (3 - (bD & 3))}); /* crclr */", extra_callees
            ops = {193: "^", 257: "&", 449: "|"}
            if xop in ops:
                expr = f"({getA} {ops[xop]} {getB})"
            elif xop == 289:
                expr = f"(({getA} == {getB}) ? 1u : 0u)"
            elif xop == 33:
                expr = f"(({getA} | {getB}) ^ 1u)"
            elif xop == 129:
                expr = f"({getA} & ({getB} ^ 1u))"
            elif xop == 225:
                expr = f"(({getA} & {getB}) ^ 1u)"
            else:
                expr = f"({getA} | ({getB} ^ 1u))"
            bit_mask = 1 << (3 - (bD & 3))
            return f"ctx.cr[{bD >> 2}] = (ctx.cr[{bD >> 2}] & ~uint8_t({bit_mask})) | uint8_t({expr} << {3 - (bD & 3)});", extra_callees

    # Integer arithmetic / logic
    if op == 8:  # subfic
        return f"{{ uint64_t s = uint64_t(uint32_t(~ctx.r[{ra}])) + uint64_t(uint32_t({simm})) + 1ULL; ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}", extra_callees
    if op == 7:  # mulli
        return f"ctx.r[{rd}] = uint32_t(int32_t(ctx.r[{ra}]) * {simm});", extra_callees
    if op == 14:  # addi / li
        if ra == 0:
            return f"ctx.r[{rd}] = 0x{u32(simm):08X}u;", extra_callees
        return f"ctx.r[{rd}] = ctx.r[{ra}] + uint32_t({simm});", extra_callees
    if op == 15:  # addis / lis
        val = u32(simm << 16)
        if ra == 0:
            return f"ctx.r[{rd}] = 0x{val:08X}u;", extra_callees
        return f"ctx.r[{rd}] = ctx.r[{ra}] + 0x{val:08X}u;", extra_callees
    if op == 12:  # addic
        return f"{{ uint64_t s = uint64_t(ctx.r[{ra}]) + uint64_t(uint32_t({simm})); ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}", extra_callees
    if op == 13:  # addic.
        return f"{{ uint64_t s = uint64_t(ctx.r[{ra}]) + uint64_t(uint32_t({simm})); ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); ctx.set_cr0(int32_t(ctx.r[{rd}])); }}", extra_callees
    if op == 24:  # ori
        if rd == 0 and ra == 0 and uimm == 0:
            return "/* nop */", extra_callees
        return f"ctx.r[{ra}] = ctx.r[{rd}] | 0x{uimm:04X}u;", extra_callees
    if op == 25:  # oris
        return f"ctx.r[{ra}] = ctx.r[{rd}] | 0x{uimm << 16:08X}u;", extra_callees
    if op == 26:  # xori
        return f"ctx.r[{ra}] = ctx.r[{rd}] ^ 0x{uimm:04X}u;", extra_callees
    if op == 27:  # xoris
        return f"ctx.r[{ra}] = ctx.r[{rd}] ^ 0x{uimm << 16:08X}u;", extra_callees
    if op == 28:  # andi.
        return f"ctx.r[{ra}] = ctx.r[{rd}] & 0x{uimm:04X}u; ctx.set_cr0(int32_t(ctx.r[{ra}]));", extra_callees
    if op == 29:  # andis.
        return f"ctx.r[{ra}] = ctx.r[{rd}] & 0x{uimm << 16:08X}u; ctx.set_cr0(int32_t(ctx.r[{ra}]));", extra_callees

    # Compare
    if op == 11:  # cmpwi
        crf = rd >> 2
        return f"ctx.cmp_s({crf}, int32_t(ctx.r[{ra}]), {simm});", extra_callees
    if op == 10:  # cmplwi
        crf = rd >> 2
        return f"ctx.cmp_u({crf}, ctx.r[{ra}], {uimm}u);", extra_callees

    # Rotate / mask (rlwimi, rlwinm)
    if op == 20:  # rlwimi
        sh = rb
        mb = (insn >> 6) & 0x1F
        me = (insn >> 1) & 0x1F
        mask = 0
        i = mb
        while True:
            mask |= 1 << (31 - i)
            if i == me:
                break
            i = (i + 1) & 0x1F
        rot = f"std::rotl(ctx.r[{rd}], {sh})" if sh else f"ctx.r[{rd}]"
        stmt = f"ctx.r[{ra}] = ({rot} & 0x{mask:08X}u) | (ctx.r[{ra}] & ~0x{mask:08X}u);"
        if rc:
            stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
        return stmt, extra_callees
    if op == 21:  # rlwinm
        sh = rb
        mb = (insn >> 6) & 0x1F
        me = (insn >> 1) & 0x1F
        mask = 0
        i = mb
        while True:
            mask |= 1 << (31 - i)
            if i == me:
                break
            i = (i + 1) & 0x1F
        rot = f"std::rotl(ctx.r[{rd}], {sh})" if sh else f"ctx.r[{rd}]"
        stmt = f"ctx.r[{ra}] = {rot} & 0x{mask:08X}u;"
        if rc:
            stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
        return stmt, extra_callees
    if op == 23:  # rlwnm
        mb = (insn >> 6) & 0x1F
        me = (insn >> 1) & 0x1F
        mask = 0
        i = mb
        while True:
            mask |= 1 << (31 - i)
            if i == me:
                break
            i = (i + 1) & 0x1F
        stmt = f"ctx.r[{ra}] = std::rotl(ctx.r[{rd}], int(ctx.r[{rb}] & 31u)) & 0x{mask:08X}u;"
        if rc:
            stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
        return stmt, extra_callees

    # Loads / stores
    load_store_map = {
        32: ("lwz", "mem.read32", False, False),
        33: ("lwzu", "mem.read32", True, False),
        34: ("lbz", "mem.read8", False, False),
        35: ("lbzu", "mem.read8", True, False),
        40: ("lhz", "mem.read16", False, False),
        41: ("lhzu", "mem.read16", True, False),
        36: ("stw", "mem.write32", False, True),
        37: ("stwu", "mem.write32", True, True),
        38: ("stb", "mem.write8", False, True),
        39: ("stbu", "mem.write8", True, True),
        44: ("sth", "mem.write16", False, True),
        45: ("sthu", "mem.write16", True, True),
    }
    if op in load_store_map:
        _mnem, fn, update, is_store = load_store_map[op]
        ea = f"({ra_or_zero()} + uint32_t({simm}))"
        if update:
            if is_store:
                cast = "uint8_t" if "8" in fn else ("uint16_t" if "16" in fn else "uint32_t")
                return f"{{ uint32_t ea = {ea}; {fn}(ea, {cast}(ctx.r[{rd}])); ctx.r[{ra}] = ea; }}", extra_callees
            return f"{{ uint32_t ea = {ea}; ctx.r[{rd}] = {fn}(ea); ctx.r[{ra}] = ea; }}", extra_callees
        else:
            if is_store:
                cast = "uint8_t" if "8" in fn else ("uint16_t" if "16" in fn else "uint32_t")
                return f"{fn}({ea}, {cast}(ctx.r[{rd}]));", extra_callees
            return f"ctx.r[{rd}] = {fn}({ea});", extra_callees

    if op == 42:  # lha
        return f"ctx.r[{rd}] = uint32_t(int32_t(int16_t(mem.read16({ra_or_zero()} + uint32_t({simm})))));", extra_callees
    if op == 43:  # lhau
        return f"{{ uint32_t ea = {ra_or_zero()} + uint32_t({simm}); ctx.r[{rd}] = uint32_t(int32_t(int16_t(mem.read16(ea)))); ctx.r[{ra}] = ea; }}", extra_callees
    if op == 46:  # lmw
        return f"for (uint32_t r = {rd}; r < 32; ++r) ctx.r[r] = mem.read32({ra_or_zero()} + uint32_t({simm}) + (r - {rd}) * 4u);", extra_callees
    if op == 47:  # stmw
        return f"for (uint32_t r = {rd}; r < 32; ++r) mem.write32({ra_or_zero()} + uint32_t({simm}) + (r - {rd}) * 4u, ctx.r[r]);", extra_callees
    if op == 48:  # lfs
        return f"{{ const float v = mem.read_f32({ra_or_zero()} + uint32_t({simm})); ctx.f[{rd}] = f32_to_f64(v); ctx.ps1[{rd}] = v; }}", extra_callees
    if op == 49:  # lfsu
        return f"{{ uint32_t ea = {ra_or_zero()} + uint32_t({simm}); {{ const float v = mem.read_f32(ea); ctx.f[{rd}] = f32_to_f64(v); ctx.ps1[{rd}] = v; }} ctx.r[{ra}] = ea; }}", extra_callees
    if op == 50:  # lfd
        return f"ctx.f[{rd}] = mem.read_f64({ra_or_zero()} + uint32_t({simm}));", extra_callees
    if op == 51:  # lfdu
        return f"{{ uint32_t ea = {ra_or_zero()} + uint32_t({simm}); ctx.f[{rd}] = mem.read_f64(ea); ctx.r[{ra}] = ea; }}", extra_callees
    if op == 52:  # stfs
        return f"mem.write_f32({ra_or_zero()} + uint32_t({simm}), f64_to_f32(ctx.f[{rd}]));", extra_callees
    if op == 53:  # stfsu
        return f"{{ uint32_t ea = {ra_or_zero()} + uint32_t({simm}); mem.write_f32(ea, f64_to_f32(ctx.f[{rd}])); ctx.r[{ra}] = ea; }}", extra_callees
    if op == 54:  # stfd
        return f"mem.write_f64({ra_or_zero()} + uint32_t({simm}), ctx.f[{rd}]);", extra_callees
    if op == 55:  # stfdu
        return f"{{ uint32_t ea = {ra_or_zero()} + uint32_t({simm}); mem.write_f64(ea, ctx.f[{rd}]); ctx.r[{ra}] = ea; }}", extra_callees
    if op == 56:  # psq_l
        d12 = sign_ext(insn & 0xFFF, 12)
        w_bit = (insn >> 15) & 1
        i_reg = (insn >> 12) & 7
        return f"{{ uint32_t ea = {ra_or_zero()} + uint32_t({d12}); ctx.f[{rd}] = f32_to_f64(mem.read_psq(ea, ctx.gqr[{i_reg}], 0)); ctx.ps1[{rd}] = { '1.0f' if w_bit else f'mem.read_psq(ea, ctx.gqr[{i_reg}], 1)' }; }}", extra_callees
    if op == 60:  # psq_st
        d12 = sign_ext(insn & 0xFFF, 12)
        w_bit = (insn >> 15) & 1
        i_reg = (insn >> 12) & 7
        st1 = "" if w_bit else f" mem.write_psq(ea, ctx.gqr[{i_reg}], 1, ctx.ps1[{rd}]);"
        return f"{{ uint32_t ea = {ra_or_zero()} + uint32_t({d12}); mem.write_psq(ea, ctx.gqr[{i_reg}], 0, f64_to_f32(ctx.f[{rd}]));{st1} }}", extra_callees
    if op == 4:  # Paired-single arithmetic
        xop = (insn >> 1) & 0x1F
        frc = (insn >> 6) & 0x1F
        # Paired-single arithmetic: computed in double and rounded once (Broadway fuses multiply-add)
        a0, b0, c0 = f"ctx.f[{ra}]", f"ctx.f[{rb}]", f"ctx.f[{frc}]"
        a1, b1, c1 = f"double(ctx.ps1[{ra}])", f"double(ctx.ps1[{rb}])", f"double(ctx.ps1[{frc}])"
        def ps2(e0, e1):
            return f"{{ const double p0 = {e0}, p1 = {e1}; ctx.f[{rd}] = double(float(p0)); ctx.ps1[{rd}] = float(p1); }}"
        if xop == 21:  # ps_add
            return ps2(f"{a0} + {b0}", f"{a1} + {b1}"), extra_callees
        if xop == 20:  # ps_sub
            return ps2(f"{a0} - {b0}", f"{a1} - {b1}"), extra_callees
        if xop == 25:  # ps_mul
            return ps2(f"{a0} * {c0}", f"{a1} * {c1}"), extra_callees
        if xop == 29:  # ps_madd
            return ps2(f"{a0} * {c0} + {b0}", f"{a1} * {c1} + {b1}"), extra_callees
        if xop == 28:  # ps_msub
            return ps2(f"{a0} * {c0} - {b0}", f"{a1} * {c1} - {b1}"), extra_callees
        if xop == 31:  # ps_nmadd
            return ps2(f"-({a0} * {c0} + {b0})", f"-({a1} * {c1} + {b1})"), extra_callees
        if xop == 30:  # ps_nmsub
            return ps2(f"-({a0} * {c0} - {b0})", f"-({a1} * {c1} - {b1})"), extra_callees
        if xop == 10:  # ps_sum0
            return ps2(f"{a0} + {b1}", c1), extra_callees
        if xop == 11:  # ps_sum1
            return ps2(c0, f"{a0} + {b1}"), extra_callees
        if xop == 12:  # ps_muls0
            return ps2(f"{a0} * {c0}", f"{a1} * {c0}"), extra_callees
        if xop == 13:  # ps_muls1
            return ps2(f"{a0} * {c1}", f"{a1} * {c1}"), extra_callees
        if xop == 14:  # ps_madds0
            return ps2(f"{a0} * {c0} + {b0}", f"{a1} * {c0} + {b1}"), extra_callees
        if xop == 15:  # ps_madds1
            return ps2(f"{a0} * {c1} + {b0}", f"{a1} * {c1} + {b1}"), extra_callees
        if xop == 23:  # ps_sel
            return f"ctx.f[{rd}] = (float(ctx.f[{ra}]) >= 0.0f) ? double(float(ctx.f[{frc}])) : double(float(ctx.f[{rb}])); ctx.ps1[{rd}] = (ctx.ps1[{ra}] >= 0.0f) ? ctx.ps1[{frc}] : ctx.ps1[{rb}];", extra_callees
        if xop == 24:  # ps_res
            return f"ctx.f[{rd}] = double(1.0f / float(ctx.f[{rb}])); ctx.ps1[{rd}] = 1.0f / ctx.ps1[{rb}];", extra_callees
        if xop == 26:  # ps_rsqrte
            return f"ctx.f[{rd}] = double(1.0f / std::sqrt(float(ctx.f[{rb}]))); ctx.ps1[{rd}] = 1.0f / std::sqrt(ctx.ps1[{rb}]);", extra_callees
        xop10 = (insn >> 1) & 0x3FF
        if xop10 == 72:  # ps_mr
            return f"ctx.f[{rd}] = ctx.f[{rb}]; ctx.ps1[{rd}] = ctx.ps1[{rb}];", extra_callees
        if xop10 == 40:  # ps_neg
            return f"ctx.f[{rd}] = -ctx.f[{rb}]; ctx.ps1[{rd}] = -ctx.ps1[{rb}];", extra_callees
        if xop10 == 264:  # ps_abs
            return f"ctx.f[{rd}] = std::fabs(ctx.f[{rb}]); ctx.ps1[{rd}] = std::fabs(ctx.ps1[{rb}]);", extra_callees
        if xop10 == 136:  # ps_nabs
            return f"ctx.f[{rd}] = -std::fabs(ctx.f[{rb}]); ctx.ps1[{rd}] = -std::fabs(ctx.ps1[{rb}]);", extra_callees
        if xop10 in (0, 32):  # ps_cmpu0 / ps_cmpo0
            return f"ctx.cmp_f({rd >> 2}, double(float(ctx.f[{ra}])), double(float(ctx.f[{rb}])));", extra_callees
        if xop10 in (64, 96):  # ps_cmpu1 / ps_cmpo1
            return f"ctx.cmp_f({rd >> 2}, double(ctx.ps1[{ra}]), double(ctx.ps1[{rb}]));", extra_callees
        if xop10 == 1014:  # dcbz_l (locked cache; treated as dcbz)
            return f"mem.zero_bytes(({ra_or_zero()} + ctx.r[{rb}]) & ~31u, 32u);", extra_callees
        if xop10 == 528:  # ps_merge00
            return f"{{ float a0 = f64_to_f32(ctx.f[{ra}]), b0 = f64_to_f32(ctx.f[{rb}]); ctx.f[{rd}] = f32_to_f64(a0); ctx.ps1[{rd}] = b0; }}", extra_callees
        if xop10 == 560:  # ps_merge01
            return f"{{ float a0 = f64_to_f32(ctx.f[{ra}]), b1 = ctx.ps1[{rb}]; ctx.f[{rd}] = f32_to_f64(a0); ctx.ps1[{rd}] = b1; }}", extra_callees
        if xop10 == 592:  # ps_merge10
            return f"{{ float a1 = ctx.ps1[{ra}], b0 = f64_to_f32(ctx.f[{rb}]); ctx.f[{rd}] = f32_to_f64(a1); ctx.ps1[{rd}] = b0; }}", extra_callees
        if xop10 == 624:  # ps_merge11
            return f"{{ float a1 = ctx.ps1[{ra}], b1 = ctx.ps1[{rb}]; ctx.f[{rd}] = f32_to_f64(a1); ctx.ps1[{rd}] = b1; }}", extra_callees
        xop6 = (insn >> 1) & 0x3F
        w_bit = (insn >> 10) & 1
        if xop6 in (6, 7, 38, 39):  # psq_lx, psq_stx, psq_lux, psq_stux (quantized through GQR[I])
            iq = (insn >> 7) & 7
            g = f"ctx.gqr[{iq}]"
            upd = f" ctx.r[{ra}] = ea;" if xop6 in (38, 39) else ""
            ea = f"uint32_t ea = {ra_or_zero()} + ctx.r[{rb}];"
            if xop6 in (6, 38):
                ps1 = "1.0f" if w_bit else f"mem.read_psq(ea, {g}, 1)"
                return f"{{ {ea} ctx.f[{rd}] = f32_to_f64(mem.read_psq(ea, {g}, 0)); ctx.ps1[{rd}] = {ps1};{upd} }}", extra_callees
            st1 = "" if w_bit else f" mem.write_psq(ea, {g}, 1, ctx.ps1[{rd}]);"
            return f"{{ {ea} mem.write_psq(ea, {g}, 0, f64_to_f32(ctx.f[{rd}]));{st1}{upd} }}", extra_callees
    if op == 59:  # Single-precision FP
        xop = (insn >> 1) & 0x1F
        frc = (insn >> 6) & 0x1F
        if xop == 21:  # fadds
            return f"{{ const float r = float(ctx.f[{ra}] + ctx.f[{rb}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 20:  # fsubs
            return f"{{ const float r = float(ctx.f[{ra}] - ctx.f[{rb}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 25:  # fmuls
            return f"{{ const float r = float(ctx.f[{ra}] * ctx.f[{frc}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 18:  # fdivs
            return f"{{ const float r = float(ctx.f[{ra}] / ctx.f[{rb}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 29:  # fmadds
            return f"{{ const float r = float(ctx.f[{ra}] * ctx.f[{frc}] + ctx.f[{rb}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 28:  # fmsubs
            return f"{{ const float r = float(ctx.f[{ra}] * ctx.f[{frc}] - ctx.f[{rb}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 31:  # fnmadds
            return f"{{ const float r = float(-(ctx.f[{ra}] * ctx.f[{frc}] + ctx.f[{rb}])); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 30:  # fnmsubs
            return f"{{ const float r = float(-(ctx.f[{ra}] * ctx.f[{frc}] - ctx.f[{rb}])); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 24:  # fres
            return f"{{ const float r = float(1.0 / ctx.f[{rb}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 22:  # fsqrts
            return f"{{ const float r = float(std::sqrt(ctx.f[{rb}])); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
    if op == 63:  # FPSCR / double FP
        xop = (insn >> 1) & 0x3FF
        xop5 = (insn >> 1) & 0x1F
        frc = (insn >> 6) & 0x1F
        if xop == 0 or xop == 32:  # fcmpu / fcmpo
            return f"ctx.cmp_f({rd >> 2}, ctx.f[{ra}], ctx.f[{rb}]);", extra_callees
        if xop == 72:  # fmr
            return f"ctx.f[{rd}] = ctx.f[{rb}];", extra_callees
        if xop == 40:  # fneg
            return f"ctx.f[{rd}] = -ctx.f[{rb}];", extra_callees
        if xop == 264:  # fabs
            return f"ctx.f[{rd}] = std::abs(ctx.f[{rb}]);", extra_callees
        if xop == 12:  # frsp
            return f"{{ const float r = float(ctx.f[{rb}]); ctx.f[{rd}] = r; ctx.ps1[{rd}] = r; }}", extra_callees
        if xop == 15:  # fctiwz
            return f"{{ const double v = ctx.f[{rb}]; const int32_t i = v != v ? INT32_MIN : v >= 2147483647.0 ? INT32_MAX : v <= -2147483648.0 ? INT32_MIN : int32_t(v); ctx.f[{rd}] = std::bit_cast<double>(0xFFF8000000000000ull | uint32_t(i)); }}", extra_callees
        if xop5 == 21:  # fadd
            return f"ctx.f[{rd}] = ctx.f[{ra}] + ctx.f[{rb}];", extra_callees
        if xop5 == 20:  # fsub
            return f"ctx.f[{rd}] = ctx.f[{ra}] - ctx.f[{rb}];", extra_callees
        if xop5 == 25:  # fmul
            return f"ctx.f[{rd}] = ctx.f[{ra}] * ctx.f[{frc}];", extra_callees
        if xop5 == 18:  # fdiv
            return f"ctx.f[{rd}] = ctx.f[{ra}] / ctx.f[{rb}];", extra_callees
        if xop5 == 29:  # fmadd
            return f"ctx.f[{rd}] = ctx.f[{ra}] * ctx.f[{frc}] + ctx.f[{rb}];", extra_callees
        if xop5 == 28:  # fmsub
            return f"ctx.f[{rd}] = ctx.f[{ra}] * ctx.f[{frc}] - ctx.f[{rb}];", extra_callees
        if xop5 == 31:  # fnmadd
            return f"ctx.f[{rd}] = -(ctx.f[{ra}] * ctx.f[{frc}] + ctx.f[{rb}]);", extra_callees
        if xop5 == 30:  # fnmsub
            return f"ctx.f[{rd}] = -(ctx.f[{ra}] * ctx.f[{frc}] - ctx.f[{rb}]);", extra_callees
        if xop5 == 23:  # fsel
            return f"ctx.f[{rd}] = (ctx.f[{ra}] >= 0.0) ? ctx.f[{frc}] : ctx.f[{rb}];", extra_callees
        if xop5 == 26:  # frsqrte
            return f"ctx.f[{rd}] = 1.0 / std::sqrt(ctx.f[{rb}]);", extra_callees
        if xop5 == 22:  # fsqrt
            return f"ctx.f[{rd}] = std::sqrt(ctx.f[{rb}]);", extra_callees
        if xop == 38:  # mtfsb1
            return f"ctx.fpscr |= (1u << (31 - {rd}));", extra_callees
        if xop == 70:  # mtfsb0
            return f"ctx.fpscr &= ~(1u << (31 - {rd}));", extra_callees
        if xop == 711:  # mtfsf
            return f"ctx.fpscr = uint32_t(std::bit_cast<uint64_t>(ctx.f[{rb}]));", extra_callees
        if xop == 583:  # mffs
            return f"ctx.f[{rd}] = std::bit_cast<double>(uint64_t(ctx.fpscr));", extra_callees

    # Extended opcode 31
    if op == 31:
        xop = (insn >> 1) & 0x3FF
        if xop == 0:  # cmpw
            return f"ctx.cmp_s({rd >> 2}, int32_t(ctx.r[{ra}]), int32_t(ctx.r[{rb}]));", extra_callees
        if xop == 32:  # cmplw
            return f"ctx.cmp_u({rd >> 2}, ctx.r[{ra}], ctx.r[{rb}]);", extra_callees
        if xop == 444:  # or / mr
            if rd == rb:
                stmt = f"ctx.r[{ra}] = ctx.r[{rd}];"
            else:
                stmt = f"ctx.r[{ra}] = ctx.r[{rd}] | ctx.r[{rb}];"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 266:  # add
            stmt = f"ctx.r[{rd}] = ctx.r[{ra}] + ctx.r[{rb}];"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 40:  # subf
            stmt = f"ctx.r[{rd}] = ctx.r[{rb}] - ctx.r[{ra}];"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 28:  # and
            stmt = f"ctx.r[{ra}] = ctx.r[{rd}] & ctx.r[{rb}];"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 316:  # xor
            stmt = f"ctx.r[{ra}] = ctx.r[{rd}] ^ ctx.r[{rb}];"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 124:  # nor / not
            stmt = f"ctx.r[{ra}] = ~(ctx.r[{rd}] | ctx.r[{rb}]);"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 24:  # slw
            stmt = f"ctx.r[{ra}] = (ctx.r[{rb}] & 0x20u) ? 0u : (ctx.r[{rd}] << (ctx.r[{rb}] & 0x1Fu));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 536:  # srw
            stmt = f"ctx.r[{ra}] = (ctx.r[{rb}] & 0x20u) ? 0u : (ctx.r[{rd}] >> (ctx.r[{rb}] & 0x1Fu));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 339:  # mfspr
            spr = ((rb & 0x1F) << 5) | (ra & 0x1F)
            if spr == 8:
                return f"ctx.r[{rd}] = ctx.lr;", extra_callees
            if spr == 9:
                return f"ctx.r[{rd}] = ctx.ctr;", extra_callees
            if spr == 1:
                return f"ctx.r[{rd}] = ctx.xer;", extra_callees
        if xop == 467:  # mtspr
            spr = ((rb & 0x1F) << 5) | (ra & 0x1F)
            if spr == 8:
                return f"ctx.lr = ctx.r[{rd}];", extra_callees
            if spr == 9:
                return f"ctx.ctr = ctx.r[{rd}];", extra_callees
            if spr == 1:
                return f"ctx.xer = ctx.r[{rd}];", extra_callees
            if 912 <= spr <= 919:
                return f"ctx.gqr[{spr - 912}] = ctx.r[{rd}];", extra_callees
            return f"/* mtspr spr={spr}, r{rd} */", extra_callees
        if xop == 339 or xop == 371:  # mfspr / mftb
            spr = ((rb & 0x1F) << 5) | (ra & 0x1F)
            if spr == 8:
                return f"ctx.r[{rd}] = ctx.lr;", extra_callees
            if spr == 9:
                return f"ctx.r[{rd}] = ctx.ctr;", extra_callees
            if spr == 1:
                return f"ctx.r[{rd}] = ctx.xer;", extra_callees
            if 912 <= spr <= 919:
                return f"ctx.r[{rd}] = ctx.gqr[{spr - 912}];", extra_callees
            if spr == 268:
                return f"ctx.r[{rd}] = swa_mftbl();", extra_callees
            if spr == 269:
                return f"ctx.r[{rd}] = swa_mftbu();", extra_callees
            return f"ctx.r[{rd}] = 0u; /* mfspr spr={spr} */", extra_callees
        if xop == 83:  # mfmsr
            return f"ctx.r[{rd}] = ctx.msr;", extra_callees
        if xop == 146:  # mtmsr
            return f"ctx.msr = ctx.r[{rd}];", extra_callees
        if xop == 19:  # mfcr
            return f"ctx.r[{rd}] = ctx.get_cr();", extra_callees
        if xop == 144:  # mtcrf: only the CR fields selected by CRM are written
            crm = (insn >> 12) & 0xFF
            if crm == 0xFF:
                return f"ctx.set_cr(ctx.r[{rd}]);", extra_callees
            fields = " ".join(f"ctx.cr[{i}] = uint8_t((ctx.r[{rd}] >> {28 - i * 4}) & 0xFu);" for i in range(8) if (crm >> (7 - i)) & 1)
            return fields, extra_callees
        if xop in (54, 86, 470, 598, 982, 1014):  # dcbst, dcbf, dcbi, sync, icbi, dcbz
            if xop == 1014:
                return f"mem.zero_bytes(({ra_or_zero()} + ctx.r[{rb}]) & ~31u, 32u); /* dcbz */", extra_callees
            return "/* cache/sync */", extra_callees
        if xop in (595, 210, 659):  # mfsr, mtsr, mfsrin
            if xop == 595:
                return f"ctx.r[{rd}] = 0u; /* mfsr */", extra_callees
            return "/* mtsr */", extra_callees
        if xop == 26:  # cntlzw
            stmt = f"ctx.r[{ra}] = uint32_t(std::countl_zero(ctx.r[{rd}]));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 235:  # mullw
            stmt = f"ctx.r[{rd}] = uint32_t(int32_t(ctx.r[{ra}]) * int32_t(ctx.r[{rb}]));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 75:  # mulhw
            stmt = f"ctx.r[{rd}] = uint32_t((int64_t(int32_t(ctx.r[{ra}])) * int64_t(int32_t(ctx.r[{rb}]))) >> 32);"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 11:  # mulhwu
            stmt = f"ctx.r[{rd}] = uint32_t((uint64_t(ctx.r[{ra}]) * uint64_t(ctx.r[{rb}])) >> 32);"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 491:  # divw
            stmt = f"ctx.r[{rd}] = (ctx.r[{rb}] == 0u || (ctx.r[{ra}] == 0x80000000u && ctx.r[{rb}] == 0xFFFFFFFFu)) ? ((int32_t(ctx.r[{ra}]) < 0) ? 0xFFFFFFFFu : 0u) : uint32_t(int32_t(ctx.r[{ra}]) / int32_t(ctx.r[{rb}]));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 459:  # divwu
            stmt = f"ctx.r[{rd}] = ctx.r[{rb}] ? (ctx.r[{ra}] / ctx.r[{rb}]) : 0u;"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 23:  # lwzx
            return f"ctx.r[{rd}] = mem.read32({ra_or_zero()} + ctx.r[{rb}]);", extra_callees
        if xop == 55:  # lwzux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; ctx.r[{rd}] = mem.read32(ea); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 87:  # lbzx
            return f"ctx.r[{rd}] = mem.read8({ra_or_zero()} + ctx.r[{rb}]);", extra_callees
        if xop == 119:  # lbzux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; ctx.r[{rd}] = mem.read8(ea); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 20:  # lwarx
            return f"ctx.r[{rd}] = mem.read32({ra_or_zero()} + ctx.r[{rb}]);", extra_callees
        if xop == 150:  # stwcx.
            return f"mem.write32({ra_or_zero()} + ctx.r[{rb}], ctx.r[{rd}]); ctx.cr[0] = 2u;", extra_callees
        if xop == 279:  # lhzx
            return f"ctx.r[{rd}] = mem.read16({ra_or_zero()} + ctx.r[{rb}]);", extra_callees
        if xop == 311:  # lhzux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; ctx.r[{rd}] = mem.read16(ea); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 343:  # lhax
            return f"ctx.r[{rd}] = uint32_t(int32_t(int16_t(mem.read16({ra_or_zero()} + ctx.r[{rb}]))));", extra_callees
        if xop == 215:  # stbx
            return f"mem.write8({ra_or_zero()} + ctx.r[{rb}], uint8_t(ctx.r[{rd}]));", extra_callees
        if xop == 247:  # stbux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; mem.write8(ea, uint8_t(ctx.r[{rd}])); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 534:  # lwbrx
            return f"ctx.r[{rd}] = __builtin_bswap32(mem.read32({ra_or_zero()} + ctx.r[{rb}]));", extra_callees
        if xop == 918:  # sthbrx
            return f"mem.write16({ra_or_zero()} + ctx.r[{rb}], __builtin_bswap16(uint16_t(ctx.r[{rd}])));", extra_callees
        if xop in (246, 278):  # dcbtst, dcbt
            return "/* cache touch */;", extra_callees
        if xop == 407:  # sthx
            return f"mem.write16({ra_or_zero()} + ctx.r[{rb}], uint16_t(ctx.r[{rd}]));", extra_callees
        if xop == 439:  # sthux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; mem.write16(ea, uint16_t(ctx.r[{rd}])); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 535:  # lfsx
            return f"{{ const float v = mem.read_f32({ra_or_zero()} + ctx.r[{rb}]); ctx.f[{rd}] = f32_to_f64(v); ctx.ps1[{rd}] = v; }}", extra_callees
        if xop == 567:  # lfsux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; {{ const float v = mem.read_f32(ea); ctx.f[{rd}] = f32_to_f64(v); ctx.ps1[{rd}] = v; }} ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 599:  # lfdx
            return f"ctx.f[{rd}] = mem.read_f64({ra_or_zero()} + ctx.r[{rb}]);", extra_callees
        if xop == 631:  # lfdux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; ctx.f[{rd}] = mem.read_f64(ea); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 663:  # stfsx
            return f"mem.write_f32({ra_or_zero()} + ctx.r[{rb}], f64_to_f32(ctx.f[{rd}]));", extra_callees
        if xop == 695:  # stfsux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; mem.write_f32(ea, f64_to_f32(ctx.f[{rd}])); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 727:  # stfdx
            return f"mem.write_f64({ra_or_zero()} + ctx.r[{rb}], ctx.f[{rd}]);", extra_callees
        if xop == 759:  # stfdux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; mem.write_f64(ea, ctx.f[{rd}]); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 60:  # andc
            stmt = f"ctx.r[{ra}] = ctx.r[{rd}] & ~ctx.r[{rb}];"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 412:  # orc
            stmt = f"ctx.r[{ra}] = ctx.r[{rd}] | ~ctx.r[{rb}];"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 371:  # mftb
            tbr = ((rb & 0x1F) << 5) | (ra & 0x1F)
            if tbr == 268:
                return f"ctx.r[{rd}] = swa_mftbl();", extra_callees
            if tbr == 269:
                return f"ctx.r[{rd}] = swa_mftbu();", extra_callees
            return f"ctx.r[{rd}] = swa_mftbl(); /* mftb {tbr} */", extra_callees
        if xop == 954:  # extsb
            stmt = f"ctx.r[{ra}] = uint32_t(int32_t(int8_t(ctx.r[{rd}])));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 922:  # extsh
            stmt = f"ctx.r[{ra}] = uint32_t(int32_t(int16_t(ctx.r[{rd}])));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 104:  # neg
            stmt = f"ctx.r[{rd}] = uint32_t(-int32_t(ctx.r[{ra}]));"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees
        if xop == 151:  # stwx
            return f"mem.write32({ra_or_zero()} + ctx.r[{rb}], ctx.r[{rd}]);", extra_callees
        if xop == 183:  # stwux
            return f"{{ uint32_t ea = {ra_or_zero()} + ctx.r[{rb}]; mem.write32(ea, ctx.r[{rd}]); ctx.r[{ra}] = ea; }}", extra_callees
        if xop == 792:  # sraw
            stmt = f"{{ uint32_t sh = ctx.r[{rb}] & 0x3Fu; int32_t v = int32_t(ctx.r[{rd}]); int32_t res = (sh >= 32) ? (v >> 31) : (v >> sh); uint32_t ca = (v < 0 && sh > 0 && ((uint32_t(v) & ((sh >= 32) ? 0xFFFFFFFFu : ((1u << sh) - 1u))) != 0)) ? 1u : 0u; ctx.r[{ra}] = uint32_t(res); if (ca) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop == 824:  # srawi
            stmt = f"{{ int32_t v = int32_t(ctx.r[{rd}]); uint32_t ca = (v < 0 && {rb} > 0 && ((uint32_t(v) & ((1u << {rb}) - 1u)) != 0)) ? 1u : 0u; ctx.r[{ra}] = uint32_t(v >> {rb}); if (ca) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{ra}]));"
            return stmt, extra_callees
        if xop in (8, 10, 136, 138, 200, 202):  # subfc, addc, subfe, adde, subfze, addze
            if xop == 202:  # addze
                stmt = f"{{ uint64_t s = uint64_t(ctx.r[{ra}]) + ((ctx.xer >> 29) & 1u); ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            elif xop == 200:  # subfze
                stmt = f"{{ uint64_t s = uint64_t(uint32_t(~ctx.r[{ra}])) + ((ctx.xer >> 29) & 1u); ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            elif xop == 8:  # subfc
                stmt = f"{{ uint64_t s = uint64_t(uint32_t(~ctx.r[{ra}])) + uint64_t(ctx.r[{rb}]) + 1ULL; ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            elif xop == 136:  # subfe
                stmt = f"{{ uint64_t s = uint64_t(uint32_t(~ctx.r[{ra}])) + uint64_t(ctx.r[{rb}]) + ((ctx.xer >> 29) & 1u); ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            elif xop == 10:  # addc
                stmt = f"{{ uint64_t s = uint64_t(ctx.r[{ra}]) + uint64_t(ctx.r[{rb}]); ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            else:  # adde (138)
                stmt = f"{{ uint64_t s = uint64_t(ctx.r[{ra}]) + uint64_t(ctx.r[{rb}]) + ((ctx.xer >> 29) & 1u); ctx.r[{rd}] = uint32_t(s); if (s >> 32) ctx.xer |= (1u << 29); else ctx.xer &= ~(1u << 29); }}"
            if rc:
                stmt += f" ctx.set_cr0(int32_t(ctx.r[{rd}]));"
            return stmt, extra_callees

    return f"/* TODO unimplemented PPC 0x{insn:08X} (op={op}) at 0x{pc:08X} */", extra_callees


def main():
    dol = DolImage(DOL_PATH)
    syms = load_symbols()

    # Seed functions to lift: memcpy, memset, __start, .ctors, and main()
    hle_handled = {0x80430CE0, 0x803E6F44}
    seeds = [0x80004338, 0x8000443C, 0x8000403C]

    # Read .ctors table at file offset 0x667344
    ctors = []
    off = 0x667344
    while off + 4 <= len(dol.data):
        w = struct.unpack(">I", dol.data[off : off + 4])[0]
        if w == 0:
            break
        if dol.in_text(w):
            ctors.append(w)
        off += 4

    # 1) Unlimited-depth direct-call BFS from __start, main(), memcpy, memset, .ctors, and key ctors
    direct_seeds = [0x80004338, 0x8000443C, 0x8000403C, 0x80026860, 0x801519D8, 0x80151A28] + ctors
    to_lift = []
    seen = set()
    queue = []
    for s in direct_seeds:
        if s not in seen and s not in hle_handled:
            seen.add(s)
            to_lift.append(s)
            queue.append(s)

    direct_reachable = list(to_lift)
    while queue:
        addr = queue.pop(0)
        _, _, callees, _ = discover_function_insns(dol, addr)
        for c in sorted(callees):
            if dol.in_text(c) and c not in seen and c not in hle_handled:
                seen.add(c)
                to_lift.append(c)
                direct_reachable.append(c)
                queue.append(c)

    # 2) Scan lis + addi pairs in direct_reachable for vtables in DATA, then BFS depth 2
    vtable_queue = []
    for addr in direct_reachable:
        pcs, _, _, _ = discover_function_insns(dol, addr)
        lis_vals = {}
        for pc in pcs:
            insn = dol.read32(pc)
            op = (insn >> 26) & 0x3F
            rd = (insn >> 21) & 0x1F
            ra = (insn >> 16) & 0x1F
            if op == 15 and ra == 0:
                lis_vals[rd] = u32(sign_ext(insn & 0xFFFF, 16) << 16)
            elif op == 14 and ra in lis_vals:
                daddr = u32(lis_vals[ra] + sign_ext(insn & 0xFFFF, 16))
                if dol.in_text(daddr) and (daddr & 3) == 0:
                    if daddr not in seen and daddr not in hle_handled:
                        seen.add(daddr)
                        to_lift.append(daddr)
                        vtable_queue.append((daddr, 0, 4))
                for base in (daddr, daddr + 8):
                    for k in range(32):
                        w = dol.read_data32(base + k * 4)
                        if w is None or not dol.in_text(w) or (w & 3) != 0:
                            break
                        if w not in seen and w not in hle_handled:
                            seen.add(w)
                            to_lift.append(w)
                            vtable_queue.append((w, 0, 2))

    while vtable_queue:
        addr, d, max_d = vtable_queue.pop(0)
        if d >= max_d:
            continue
        _, _, callees, _ = discover_function_insns(dol, addr)
        for c in sorted(callees):
            if dol.in_text(c) and c not in seen and c not in hle_handled:
                seen.add(c)
                to_lift.append(c)
                vtable_queue.append((c, d + 1, max_d))

    # 3) Lift all remaining functions discovered in analysis/functions.csv and ProjectSWA_R.sel
    csv_path = BASE_DIR / "analysis" / "functions.csv"
    extra_addrs = set(syms.keys())
    if csv_path.exists():
        for line in csv_path.read_text(encoding="utf-8", errors="ignore").splitlines()[1:]:
            if not line:
                continue
            vstr = line.split(",")[0].strip()
            if vstr.startswith("0x"):
                extra_addrs.add(int(vstr, 16))
    for addr in sorted(extra_addrs):
        if dol.in_text(addr) and (addr & 3) == 0 and addr not in seen and addr not in hle_handled:
            seen.add(addr)
            to_lift.append(addr)

    # 3b) Function pointers: global lis+addi/ori sweep over TEXT, aligned words in DATA, and
    # addresses reported missing at runtime. Keep only plausible function starts (previous
    # instruction ends a function: blr, bctr, unconditional b, or zero padding).
    def plausible_func_start(a: int) -> bool:
        if not dol.in_text(a) or (a & 3) != 0 or not dol.in_text(a - 4):
            return False
        if dol.read32(a) == 0:
            return False
        prev = dol.read32(a - 4)
        return prev in (0x4E800020, 0x4E800420, 0) or (prev & 0xFC000003) == 0x48000000

    def looks_like_code(a: int) -> bool:
        pcs, _, _, _ = discover_function_insns(dol, a)
        for pc in pcs:
            insn = dol.read32(pc)
            if (insn >> 26) == 0 or lift_instruction(pc, insn, set(), a)[0].startswith("/* TODO"):
                return False
        return True

    ptr_addrs = set()
    for foff, va, sz in dol.sections:
        lis_vals = {}
        for off in range(0, sz, 4):
            insn = struct.unpack(">I", dol.data[foff + off : foff + off + 4])[0]
            op = (insn >> 26) & 0x3F
            rd = (insn >> 21) & 0x1F
            ra = (insn >> 16) & 0x1F
            if op == 15 and ra == 0:
                lis_vals[rd] = (insn & 0xFFFF) << 16
            elif op == 14 and ra != 0 and ra in lis_vals:
                ptr_addrs.add(u32(lis_vals[ra] + sign_ext(insn & 0xFFFF, 16)))
            elif op == 24 and rd in lis_vals:
                ptr_addrs.add(lis_vals[rd] | (insn & 0xFFFF))
            elif insn in (0x4E800020, 0x4E800420):
                lis_vals = {}
    for foff, va, sz in dol.data_sections:
        for off in range(0, sz - 3, 4):
            ptr_addrs.add(struct.unpack(">I", dol.data[foff + off : foff + off + 4])[0])
    missing_path = BASE_DIR / "analysis" / "runtime_missing.txt"
    if missing_path.exists():
        for line in missing_path.read_text(encoding="utf-8").split():
            ptr_addrs.add(int(line, 16))
    n_ptr = 0
    for addr in sorted(ptr_addrs):
        if addr not in seen and addr not in hle_handled and plausible_func_start(addr) and looks_like_code(addr):
            seen.add(addr)
            to_lift.append(addr)
            n_ptr += 1
    print(f"Function-pointer scan added {n_ptr} functions")

    # 4) Fixed-point direct-call/tail-call BFS over all lifted functions
    bfs_q = list(to_lift)
    while bfs_q:
        addr = bfs_q.pop(0)
        _, _, callees, _ = discover_function_insns(dol, addr)
        for c in sorted(callees):
            if dol.in_text(c) and (c & 3) == 0 and c not in seen and c not in hle_handled:
                seen.add(c)
                to_lift.append(c)
                bfs_q.append(c)

    def write_if_changed(path: Path, text: str):
        if path.exists() and path.read_text(encoding="utf-8") == text:
            return
        path.write_text(text, encoding="utf-8")

    GEN_DIR.mkdir(parents=True, exist_ok=True)
    expected_shards = set()

    hpp_lines = [
        "#pragma once",
        '#include "ppc_context.hpp"',
        '#include "memory.hpp"',
        "",
        "namespace swa::recomp {",
        "",
        "void register_lifted_functions();",
    ]
    reg_lines = [
        '#include "recomp_funcs.hpp"',
        '#include "sdk_hle.hpp"',
        "",
        "namespace swa::recomp {",
        "",
        "void register_lifted_functions() {",
    ]

    shard_size = 400
    for shard_idx in range(0, len(to_lift), shard_size):
        chunk = to_lift[shard_idx : shard_idx + shard_size]
        cpp_lines = [
            '#include "ppc_context.hpp"',
            '#include "memory.hpp"',
            '#include "sdk_hle.hpp"',
            "#include <bit>",
            "#include <cmath>",
            "#include <cstdint>",
            "",
            "namespace swa::recomp {",
            "",
        ]
        for faddr in chunk:
            pcs, labels, _, jtables = discover_function_insns(dol, faddr)
            pc_set = set(pcs)
            valid_labels = labels & pc_set
            fname = f"sub_{faddr:08X}"
            sym = syms.get(faddr, "")
            hpp_lines.append(f"void {fname}(PPCContext& ctx, WiiMemory& mem); // {sym}")
            cpp_lines.append(f"// 0x{faddr:08X} {sym}")
            cpp_lines.append(f"void {fname}(PPCContext& ctx, WiiMemory& mem) {{")
            cpp_lines.append("    (void)ctx; (void)mem;")
            # Instructions are emitted in address order, so control flow that is not plain
            # fall-through needs explicit jumps: to the entry when the function also owns code
            # below it (tail-branch into a preceding block), and across gaps in the listing.
            def is_terminator(w: int) -> bool:
                return w in (0x4E800020, 0x4E800420, 0x4C000064) or (w & 0xFC000003) == 0x48000000
            fallthrough_jumps = {}
            for i, pc in enumerate(pcs):
                nxt = pcs[i + 1] if i + 1 < len(pcs) else None
                if nxt != pc + 4 and (pc + 4) in pc_set and not is_terminator(dol.read32(pc)):
                    fallthrough_jumps[pc] = pc + 4
                    valid_labels.add(pc + 4)
            if pcs and pcs[0] != faddr:
                valid_labels.add(faddr)
                cpp_lines.append(f"    goto L_{faddr:08X};")
            for pc in pcs:
                if pc in valid_labels:
                    cpp_lines.append(f"L_{pc:08X}:;")
                insn = dol.read32(pc)
                stmt, _ = lift_instruction(pc, insn, valid_labels, faddr, jtables.get(pc))
                cpp_lines.append(f"    {stmt}")
                if pc in fallthrough_jumps:
                    cpp_lines.append(f"    goto L_{fallthrough_jumps[pc]:08X};")
            cpp_lines.append("}")
            cpp_lines.append("")
            reg_lines.append(f"    swa_register_func(0x{faddr:08X}u, &{fname});")

        cpp_lines.append("} // namespace swa::recomp")
        shard_name = f"recomp_{shard_idx // shard_size:02d}.cpp"
        expected_shards.add(shard_name)
        write_if_changed(GEN_DIR / shard_name, "\n".join(cpp_lines) + "\n")

    for old_f in GEN_DIR.glob("recomp_*.cpp"):
        if old_f.name != "recomp_funcs.cpp" and old_f.name not in expected_shards:
            old_f.unlink()

    reg_lines.append("}")
    reg_lines.append("")
    reg_lines.append("} // namespace swa::recomp")
    hpp_lines.append("")
    hpp_lines.append("} // namespace swa::recomp")

    write_if_changed(GEN_DIR / "recomp_funcs.hpp", "\n".join(hpp_lines) + "\n")
    write_if_changed(GEN_DIR / "recomp_funcs.cpp", "\n".join(reg_lines) + "\n")
    print(f"Lifted {len(to_lift)} functions into {GEN_DIR} ({(len(to_lift) + shard_size - 1) // shard_size} shards)")


if __name__ == "__main__":
    main()
