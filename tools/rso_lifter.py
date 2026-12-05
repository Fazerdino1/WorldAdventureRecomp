#!/usr/bin/env python3
"""Relocation-aware static recompiler for moduleA.rso.

The game loads moduleA.rso at a heap address only known at run time (sections live at
base + file offset, .bss is allocated separately). The module is therefore lifted as if linked
at address 0 (file offsets), using the ppc_lifter engine, and every value that depends on the
load address is rewritten to a run-time expression:
  * ADDR16_HA on lis/addis  -> "+ g_rso_delta[section]" (the paired LO part is base-independent)
  * calls / return addresses inside the module -> "g_rso_base + offset"
  * jump tables (relocated by OSLink in guest memory) -> switch on "ctr - g_rso_base"
  * REL24 to main.dol imports -> direct calls to the resolved DOL address
"""

import csv
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ppc_lifter as L  # noqa: E402

BASE_DIR = Path(__file__).resolve().parent.parent
RSO_PATH = BASE_DIR / "extracted" / "DATA" / "files" / "moduleA.rso"
SEL_CSV = BASE_DIR / "analysis" / "sel_exports.csv"
GEN_DIR = BASE_DIR / "src" / "generated_rso"

R_ADDR32, R_ADDR16_LO, R_ADDR16_HA, R_REL24 = 1, 4, 6, 10
FAKE_BSS_BASE = 0x00400000  # .bss is not in the file; give it a private static range
EXT_CALL_BASE = 0xFF000000  # REL24 to main.dol: branch to EXT_CALL_BASE + site, mapped back below


def be32(b, o):
    return struct.unpack(">I", b[o : o + 4])[0]


class RsoImage:
    """Duck-types ppc_lifter.DolImage over the module linked at address 0."""

    def __init__(self, path: Path):
        raw = path.read_bytes()
        self.raw = raw
        nsec = be32(raw, 0x08)
        sec_off = be32(raw, 0x0C)
        self.secs = [(be32(raw, sec_off + i * 8), be32(raw, sec_off + i * 8 + 4)) for i in range(nsec)]
        self.bss_sec = next(i for i, (o, s) in enumerate(self.secs) if o == 0 and s != 0)
        self.text_sec = 1
        self.prolog = self.secs[raw[0x20]][0] + be32(raw, 0x24)
        self.epilog = self.secs[raw[0x21]][0] + be32(raw, 0x28)
        self.unresolved = self.secs[raw[0x22]][0] + be32(raw, 0x2C)

        t_off, t_size = self.secs[self.text_sec]
        self.sections = [(t_off, t_off, t_size)]  # (file offset, vaddr, size) like DolImage
        self.data_sections = [(o, o, s) for i, (o, s) in enumerate(self.secs) if o and s and i != self.text_sec]
        self.data = bytearray(raw)

        self.ha_sites = {}  # lis/addis address -> section of the relocated symbol
        self.ext_calls = {}  # branch address -> absolute main.dol target
        self.text_ptrs = set()  # module addresses of text referenced by relocations
        self.bl_targets = set()

        sel = {}
        with SEL_CSV.open(encoding="utf-8") as f:
            for row in csv.DictReader(f):
                sel[row["mangled"]] = int(row["vaddr"], 16)
        imp_off, imp_size, imp_str = be32(raw, 0x4C), be32(raw, 0x50), be32(raw, 0x54)
        imports = []
        for i in range(imp_size // 12):
            name_off = be32(raw, imp_off + i * 12)
            end = raw.index(b"\0", imp_str + name_off)
            name = raw[imp_str + name_off : end].decode("ascii", "replace")
            imports.append(sel.get(name))

        def static_base(sec):
            return FAKE_BSS_BASE if sec == self.bss_sec else self.secs[sec][0]

        def apply(off, rtype, value, ha_section, ext):
            if rtype == R_ADDR32:
                self.data[off : off + 4] = struct.pack(">I", value & 0xFFFFFFFF)
            elif rtype == R_ADDR16_LO:
                self.data[off : off + 2] = struct.pack(">H", value & 0xFFFF)
            elif rtype == R_ADDR16_HA:
                self.data[off : off + 2] = struct.pack(">H", ((value + 0x8000) >> 16) & 0xFFFF)
                if ha_section is not None:
                    self.ha_sites[off - 2] = ha_section
            elif rtype == R_REL24:
                insn = be32(self.data, off)
                target = value
                if ext:
                    self.ext_calls[off] = value
                    target = EXT_CALL_BASE + off
                elif insn & 1:
                    self.bl_targets.add(value)
                disp = (target - off) & 0x03FFFFFC
                self.data[off : off + 4] = struct.pack(">I", (insn & ~0x03FFFFFC) | disp)
            else:
                raise ValueError(f"relocation type {rtype} at 0x{off:X}")

        int_off, int_size = be32(raw, 0x30), be32(raw, 0x34)
        for i in range(int_size // 12):
            off, info, addend = struct.unpack(">III", raw[int_off + i * 12 : int_off + i * 12 + 12])
            sec = info >> 8
            value = static_base(sec) + addend
            if sec == self.text_sec and info & 0xFF != R_REL24:
                self.text_ptrs.add(value)
            apply(off, info & 0xFF, value, sec, False)

        ext_off, ext_size = be32(raw, 0x38), be32(raw, 0x3C)
        unresolved = set()
        for i in range(ext_size // 12):
            off, info, addend = struct.unpack(">III", raw[ext_off + i * 12 : ext_off + i * 12 + 12])
            sym = imports[info >> 8]
            if sym is None:
                unresolved.add(info >> 8)
                continue
            apply(off, info & 0xFF, sym + addend, None, True)
        if unresolved:
            print(f"warning: {len(unresolved)} imports not found in the SEL")

        exp_off, exp_size = be32(raw, 0x40), be32(raw, 0x44)
        self.exports = set()
        for i in range(exp_size // 16):
            off, sec = be32(raw, exp_off + i * 16 + 4), be32(raw, exp_off + i * 16 + 8)
            if sec == self.text_sec:
                self.exports.add(self.secs[sec][0] + off)

    def in_text(self, vaddr):
        o, s = self.secs[self.text_sec]
        return o <= vaddr < o + s

    def read32(self, vaddr):
        if not self.in_text(vaddr):
            raise ValueError(f"0x{vaddr:08X} not in module text")
        return be32(self.data, vaddr)

    def read_data32(self, vaddr):
        for _, va, sz in self.data_sections:
            if va <= vaddr and vaddr + 4 <= va + sz:
                return be32(self.data, vaddr)
        return None


CALL_RE = re.compile(r"swa_call\(ctx, mem, 0x([0-9A-F]{8})u\)")
LR_RE = re.compile(r"ctx\.lr = 0x([0-9A-F]{8})u;")
ASSIGN_RE = re.compile(r"^ctx\.r\[\d+\] = [^;]+;$")


def relocate_stmt(img: RsoImage, pc: int, stmt: str) -> str:
    def call_target(m):
        v = int(m.group(1), 16)
        if v >= EXT_CALL_BASE:
            return f"swa_call(ctx, mem, 0x{img.ext_calls[v - EXT_CALL_BASE]:08X}u)"
        return f"swa_call(ctx, mem, g_rso_base + 0x{v:08X}u)"

    stmt = CALL_RE.sub(call_target, stmt)
    stmt = LR_RE.sub(lambda m: f"ctx.lr = g_rso_base + 0x{m.group(1)}u;", stmt)
    stmt = stmt.replace("switch (ctx.ctr)", "switch (ctx.ctr - g_rso_base)")
    if pc in img.ha_sites:
        if not ASSIGN_RE.match(stmt):
            raise ValueError(f"unexpected HA site at 0x{pc:X}: {stmt}")
        stmt = stmt[:-1] + f" + g_rso_delta[{img.ha_sites[pc]}];"
    return stmt


def main():
    img = RsoImage(RSO_PATH)

    def plausible_start(a):
        if not img.in_text(a) or (a & 3) or not img.in_text(a - 4) or img.read32(a) == 0:
            return img.in_text(a) and a == img.secs[img.text_sec][0]
        prev = img.read32(a - 4)
        return prev in (0x4E800020, 0x4E800420, 0) or (prev & 0xFC000003) == 0x48000000

    seeds = {img.prolog, img.epilog, img.unresolved} | img.exports | img.bl_targets
    seeds |= {a for a in img.text_ptrs if plausible_start(a)}
    seen = set()
    to_lift = []
    queue = sorted(a for a in seeds if img.in_text(a) and (a & 3) == 0)
    for a in queue:
        seen.add(a)
    while queue:
        addr = queue.pop(0)
        to_lift.append(addr)
        _, _, callees, _ = L.discover_function_insns(img, addr)
        for c in sorted(callees):
            if img.in_text(c) and (c & 3) == 0 and c not in seen:
                seen.add(c)
                queue.append(c)
    to_lift.sort()

    GEN_DIR.mkdir(parents=True, exist_ok=True)
    shard_size = 400
    reg = [
        '#include "rso_runtime.hpp"',
        "",
        "namespace swa::rso {",
        "",
    ]
    table = ["const RsoFunc kRsoFunctions[] = {"]
    expected = set()
    todo = 0
    for shard_idx in range(0, len(to_lift), shard_size):
        chunk = to_lift[shard_idx : shard_idx + shard_size]
        out = [
            '#include "rso_runtime.hpp"',
            "#include <bit>",
            "#include <cmath>",
            "#include <cstdint>",
            "",
            "namespace swa::rso {",
            "",
        ]
        for faddr in chunk:
            pcs, labels, _, jtables = L.discover_function_insns(img, faddr)
            pc_set = set(pcs)
            valid_labels = labels & pc_set
            fallthrough = {}
            for i, pc in enumerate(pcs):
                nxt = pcs[i + 1] if i + 1 < len(pcs) else None
                w = img.read32(pc)
                term = w in (0x4E800020, 0x4E800420, 0x4C000064) or (w & 0xFC000003) == 0x48000000
                if nxt != pc + 4 and (pc + 4) in pc_set and not term:
                    fallthrough[pc] = pc + 4
                    valid_labels.add(pc + 4)
            name = f"rso_{faddr:08X}"
            reg.append(f"void {name}(PPCContext& ctx, WiiMemory& mem);")
            table.append(f"    {{0x{faddr:08X}u, &{name}}},")
            out.append(f"void {name}(PPCContext& ctx, WiiMemory& mem) {{")
            out.append("    (void)ctx; (void)mem;")
            if pcs and pcs[0] != faddr:
                valid_labels.add(faddr)
                out.append(f"    goto L_{faddr:08X};")
            for pc in pcs:
                if pc in valid_labels:
                    out.append(f"L_{pc:08X}:;")
                stmt, _ = L.lift_instruction(pc, img.read32(pc), valid_labels, faddr, jtables.get(pc))
                if "TODO" in stmt:
                    todo += 1
                out.append(f"    {relocate_stmt(img, pc, stmt)}")
                if pc in fallthrough:
                    out.append(f"    goto L_{fallthrough[pc]:08X};")
            out.append("}")
            out.append("")
        out.append("}  // namespace swa::rso")
        shard = f"rso_{shard_idx // shard_size:02d}.cpp"
        expected.add(shard)
        text = "\n".join(out) + "\n"
        path = GEN_DIR / shard
        if not path.exists() or path.read_text(encoding="utf-8") != text:
            path.write_text(text, encoding="utf-8")

    for old in GEN_DIR.glob("rso_*.cpp"):
        if old.name not in expected and old.name != "rso_funcs.cpp":
            old.unlink()
    table.append("};")
    reg += [""] + table + [
        "const uint32_t kRsoFunctionCount = sizeof(kRsoFunctions) / sizeof(kRsoFunctions[0]);",
        f"const uint32_t kRsoBssSection = {img.bss_sec}u;",
        f"const uint32_t kRsoFakeBssBase = 0x{FAKE_BSS_BASE:08X}u;",
        f"const uint32_t kRsoPrologOffset = 0x{img.prolog:08X}u;",
        f"const uint32_t kRsoSectionCount = {len(img.secs)}u;",
        "",
        "}  // namespace swa::rso",
    ]
    (GEN_DIR / "rso_funcs.cpp").write_text("\n".join(reg) + "\n", encoding="utf-8")
    print(f"Lifted {len(to_lift)} moduleA.rso functions into {GEN_DIR} "
          f"({(len(to_lift) + shard_size - 1) // shard_size} shards, {todo} TODO, "
          f"{len(img.ha_sites)} HA sites, {len(img.ext_calls)} external calls)")


if __name__ == "__main__":
    main()
