#!/usr/bin/env python3
"""
Static PowerPC analysis for Sonic Unleashed Wii (main.dol):
- Identifies function entry points via `bl` targets and SEL exports
- Counts paired-single SIMD instructions (Broadway/Gekko)
- Traces the initial call tree from __start (0x8000403C)
"""

import csv
import struct
from collections import Counter
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parent.parent
DOL_PATH = BASE_DIR / "extracted" / "DATA" / "sys" / "main.dol"
SEL_CSV = BASE_DIR / "analysis" / "sel_exports.csv"
OUT_DIR = BASE_DIR / "analysis"


def load_dol(path: Path):
    data = path.read_bytes()
    text_offs = struct.unpack(">7I", data[0x00:0x1C])
    text_addrs = struct.unpack(">7I", data[0x48:0x64])
    text_sizes = struct.unpack(">7I", data[0x90:0xAC])
    entry = struct.unpack(">I", data[0xE0:0xE4])[0]
    text_sections = []
    for i in range(7):
        if text_sizes[i]:
            text_sections.append((i, text_offs[i], text_addrs[i], text_sizes[i]))
    return data, entry, text_sections


def load_sel_symbols(csv_path: Path):
    syms = {}
    if not csv_path.exists():
        return syms
    with csv_path.open(encoding="utf-8") as f:
        for row in csv.DictReader(f):
            vaddr = int(row["vaddr"], 16)
            if vaddr:
                syms[vaddr] = row["demangled"] or row["mangled"]
    return syms


def sign_extend(val: int, bits: int) -> int:
    sign_bit = 1 << (bits - 1)
    return (val & (sign_bit - 1)) - (val & sign_bit)


def main():
    dol, entry, text_sections = load_dol(DOL_PATH)
    syms = load_sel_symbols(SEL_CSV)
    syms.setdefault(entry, "__start")

    call_counts = Counter()
    total_insns = 0
    ps_insns = 0
    blr_count = 0
    bctr_count = 0

    # Map vaddr -> (foff, size) for quick lookup
    def vaddr_in_text(addr: int) -> bool:
        return any(va <= addr < va + sz for _, _, va, sz in text_sections)

    for _idx, foff, vaddr, sz in text_sections:
        count = sz // 4
        total_insns += count
        words = struct.unpack(f">{count}I", dol[foff : foff + sz])
        for i, insn in enumerate(words):
            pc = vaddr + i * 4
            op = (insn >> 26) & 0x3F
            if op == 18:  # b / ba / bl / bla
                aa = (insn >> 1) & 1
                lk = insn & 1
                li = sign_extend((insn >> 2) & 0xFFFFFF, 24) << 2
                target = li if aa else (pc + li)
                target &= 0xFFFFFFFF
                if lk and vaddr_in_text(target):
                    call_counts[target] += 1
            elif op in (4, 56, 57, 60, 61):
                ps_insns += 1
            elif insn == 0x4E800020:  # blr
                blr_count += 1
            elif insn in (0x4E800420, 0x4E800421):  # bctr / bctrl
                bctr_count += 1

    all_funcs = sorted(set(call_counts.keys()) | {va for va in syms if vaddr_in_text(va)})

    # Trace direct `bl` calls from __start (and 1st-level children)
    def get_direct_calls(func_addr: int, max_insns: int = 200):
        for _idx, foff, vaddr, sz in text_sections:
            if vaddr <= func_addr < vaddr + sz:
                start_off = foff + (func_addr - vaddr)
                limit = min(max_insns, (vaddr + sz - func_addr) // 4)
                calls = []
                for i in range(limit):
                    insn = struct.unpack(">I", dol[start_off + i * 4 : start_off + (i + 1) * 4])[0]
                    if insn == 0x4E800020:  # blr
                        break
                    if ((insn >> 26) & 0x3F) == 18 and (insn & 1):
                        aa = (insn >> 1) & 1
                        li = sign_extend((insn >> 2) & 0xFFFFFF, 24) << 2
                        target = (li if aa else (func_addr + i * 4 + li)) & 0xFFFFFFFF
                        calls.append((func_addr + i * 4, target))
                return calls
        return []

    start_calls = get_direct_calls(entry, 120)

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    with (OUT_DIR / "functions.csv").open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["vaddr", "call_count", "symbol"])
        for va in all_funcs:
            w.writerow([f"0x{va:08X}", call_counts[va], syms.get(va, "")])

    with (OUT_DIR / "dol_report.txt").open("w", encoding="utf-8") as f:
        f.write("=== main.dol PowerPC Static Analysis ===\n")
        f.write(f"Total TEXT instructions: {total_insns:,} ({total_insns * 4 / 1024 / 1024:.2f} MB)\n")
        f.write(f"Estimated functions (bl targets + SEL): {len(all_funcs):,}\n")
        f.write(f"blr instructions: {blr_count:,}\n")
        f.write(f"bctr/bctrl instructions (indirect jumps/calls): {bctr_count:,}\n")
        f.write(f"Paired-single SIMD instructions: {ps_insns:,} ({ps_insns * 100.0 / total_insns:.2f}%)\n")

        f.write(f"\n=== Direct calls from __start (0x{entry:08X}) ===\n")
        for pc, target in start_calls:
            label = syms.get(target, "")
            f.write(f"  0x{pc:08X}: bl 0x{target:08X}  {label}\n")

        f.write("\n=== Top 30 most-called functions ===\n")
        for target, cnt in call_counts.most_common(30):
            label = syms.get(target, "<unknown>")
            f.write(f"  0x{target:08X} ({cnt:5d} calls)  {label}\n")

    print(f"Analyzed {total_insns:,} instructions, {len(all_funcs):,} functions.")
    print(f"Report written to {OUT_DIR / 'dol_report.txt'}")


if __name__ == "__main__":
    main()
