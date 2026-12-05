#!/usr/bin/env python3
"""
Extract sections, exported symbols, and imported symbols from Sonic Unleashed Wii
(main.dol, ProjectSWA_R.sel, and moduleA.rso).
"""

import csv
import os
import re
import struct
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parent.parent
DATA_DIR = BASE_DIR / "extracted" / "DATA"
OUT_DIR = BASE_DIR / "analysis"


def parse_dol(dol_path: Path):
    data = dol_path.read_bytes()
    text_offs = struct.unpack(">7I", data[0x00:0x1C])
    data_offs = struct.unpack(">11I", data[0x1C:0x48])
    text_addrs = struct.unpack(">7I", data[0x48:0x64])
    data_addrs = struct.unpack(">11I", data[0x64:0x90])
    text_sizes = struct.unpack(">7I", data[0x90:0xAC])
    data_sizes = struct.unpack(">11I", data[0xAC:0xD8])
    bss_addr, bss_size, entry = struct.unpack(">3I", data[0xD8:0xE4])

    sections = []
    for i in range(7):
        if text_sizes[i]:
            sections.append(("TEXT", i, text_offs[i], text_addrs[i], text_sizes[i]))
    for i in range(11):
        if data_sizes[i]:
            sections.append(("DATA", i, data_offs[i], data_addrs[i], data_sizes[i]))
    return {
        "entry": entry,
        "bss_addr": bss_addr,
        "bss_size": bss_size,
        "sections": sections,
        "raw": data,
    }


def demangle_cw(sym: str) -> str:
    """Best-effort CodeWarrior C++ symbol demangler for readability."""
    if sym.startswith("__"):
        specials = {
            "__ct__": "constructor ",
            "__dt__": "destructor ",
            "__nw__": "operator new",
            "__nwa__": "operator new[]",
            "__dl__": "operator delete",
            "__dla__": "operator delete[]",
            "__as__": "operator=",
            "__eq__": "operator==",
            "__ne__": "operator!=",
            "__pl__": "operator+",
            "__mi__": "operator-",
            "__ml__": "operator*",
            "__dv__": "operator/",
        }
        for prefix, label in specials.items():
            if sym.startswith(prefix):
                return f"{label} ({sym})"
    if "__" not in sym:
        return sym
    parts = sym.split("__", 1)
    func_name = parts[0]
    rest = parts[1]
    if rest.startswith("Q"):
        # Qualified name: Q<count><len><name>...
        idx = 1
        if idx < len(rest) and rest[idx].isdigit():
            count = int(rest[idx])
            idx += 1
            names = []
            for _ in range(count):
                m = re.match(r"(\d+)", rest[idx:])
                if not m:
                    break
                nlen = int(m.group(1))
                idx += len(m.group(1))
                names.append(rest[idx : idx + nlen])
                idx += nlen
            if names:
                return "::".join(names) + "::" + func_name
    m = re.match(r"(\d+)", rest)
    if m:
        nlen = int(m.group(1))
        cls = rest[len(m.group(1)) : len(m.group(1)) + nlen]
        if cls:
            return f"{cls}::{func_name}"
    if rest.startswith("F"):
        return f"{func_name}()"
    return sym


def parse_rso_or_sel(path: Path):
    data = path.read_bytes()
    (
        _next,
        _prev,
        num_sections,
        sec_info_off,
        name_off,
        name_size,
        version,
        bss_size,
    ) = struct.unpack(">8I", data[0x00:0x20])
    prolog_sec, epilog_sec, unres_sec, bss_sec = struct.unpack(">4B", data[0x20:0x24])
    prolog_off, epilog_off, unres_off = struct.unpack(">3I", data[0x24:0x30])
    (
        int_rel_off,
        int_rel_sz,
        ext_rel_off,
        ext_rel_sz,
        exp_off,
        exp_sz,
        exp_str_off,
        imp_off,
        imp_sz,
        imp_str_off,
    ) = struct.unpack(">10I", data[0x30:0x58])

    mod_name = data[name_off : name_off + name_size].split(b"\x00")[0].decode("ascii", "replace")

    sections = []
    for i in range(num_sections):
        off, sz = struct.unpack(">2I", data[sec_info_off + i * 8 : sec_info_off + (i + 1) * 8])
        sections.append((i, off, sz))

    exports = []
    for i in range(exp_sz // 16):
        str_off, val, sec, sym_hash = struct.unpack(">4I", data[exp_off + i * 16 : exp_off + (i + 1) * 16])
        end = data.find(b"\x00", exp_str_off + str_off)
        name = data[exp_str_off + str_off : end].decode("ascii", "replace")
        exports.append((i, sec, val, sym_hash, name, demangle_cw(name)))

    imports = []
    for i in range(imp_sz // 12):
        str_off, val, rel_off = struct.unpack(">3I", data[imp_off + i * 12 : imp_off + (i + 1) * 12])
        end = data.find(b"\x00", imp_str_off + str_off)
        name = data[imp_str_off + str_off : end].decode("ascii", "replace")
        imports.append((i, val, rel_off, name, demangle_cw(name)))

    return {
        "name": mod_name,
        "version": version,
        "bss_size": bss_size,
        "prolog": (prolog_sec, prolog_off),
        "epilog": (epilog_sec, epilog_off),
        "unresolved": (unres_sec, unres_off),
        "bss_sec": bss_sec,
        "int_rel_count": int_rel_sz // 12,
        "ext_rel_count": ext_rel_sz // 12,
        "sections": sections,
        "exports": exports,
        "imports": imports,
    }


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    dol = parse_dol(DATA_DIR / "sys" / "main.dol")
    sel = parse_rso_or_sel(DATA_DIR / "files" / "ProjectSWA_R.sel")
    rso = parse_rso_or_sel(DATA_DIR / "files" / "moduleA.rso")

    # Map SEL section index (ELF section of ProjectSWA_R.elf) to its main.dol address. The SEL
    # carries no section table, so the mapping was established from symbols of known content
    # (CMath::PI, MObject::reciFps = 1/60, vtables, small singleton pointers):
    #   1 .init (TEXT0)  2 .text (TEXT1)  6 .data (DATA5)  7 .bss  8 .sdata (DATA6)
    #   9 .sdata2 (DATA7)  11 .sbss (between .sdata and .sdata2)
    text = [vaddr for kind, _i, _f, vaddr, _s in dol["sections"] if kind == "TEXT"]
    data = [(vaddr, sz) for kind, _i, _f, vaddr, sz in dol["sections"] if kind == "DATA"]
    sdata_va, sdata_sz = data[6]
    dol_sec_map = {
        1: text[0],
        2: text[1],
        6: data[5][0],
        7: dol["bss_addr"],
        8: sdata_va,
        9: data[7][0],
        11: sdata_va + sdata_sz,
    }

    with (OUT_DIR / "sections.txt").open("w", encoding="utf-8") as f:
        f.write("=== main.dol ===\n")
        f.write(f"Entry Point: 0x{dol['entry']:08X}\n")
        f.write(f"BSS:         0x{dol['bss_addr']:08X} (size 0x{dol['bss_size']:08X})\n")
        for kind, idx, foff, vaddr, sz in dol["sections"]:
            f.write(f"  {kind}{idx:<2} file=0x{foff:06X} vaddr=0x{vaddr:08X}..0x{vaddr+sz:08X} size=0x{sz:06X}\n")

        f.write(f"\n=== ProjectSWA_R.sel ({sel['name']}) ===\n")
        for idx, off, sz in sel["sections"]:
            if off or sz:
                f.write(f"  sec[{idx:02d}] addr=0x{off:08X} size=0x{sz:06X}\n")

        f.write(f"\n=== moduleA.rso ({rso['name']}) ===\n")
        f.write(f"  BSS size: 0x{rso['bss_size']:06X} (sec {rso['bss_sec']})\n")
        f.write(f"  Prolog:   sec={rso['prolog'][0]} off=0x{rso['prolog'][1]:06X}\n")
        f.write(f"  Epilog:   sec={rso['epilog'][0]} off=0x{rso['epilog'][1]:06X}\n")
        f.write(f"  Internal relocs: {rso['int_rel_count']}\n")
        f.write(f"  External relocs: {rso['ext_rel_count']}\n")
        for idx, off, sz in rso["sections"]:
            if off or sz:
                f.write(f"  sec[{idx:02d}] file=0x{off:06X} size=0x{sz:06X}\n")

    with (OUT_DIR / "sel_exports.csv").open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["index", "section", "offset", "vaddr", "hash", "mangled", "demangled"])
        for idx, sec, val, h, name, dem in sel["exports"]:
            base = dol_sec_map.get(sec, 0)
            vaddr = base + val if base else 0
            w.writerow([idx, sec, f"0x{val:08X}", f"0x{vaddr:08X}", f"0x{h:08X}", name, dem])

    with (OUT_DIR / "rso_exports.csv").open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["index", "section", "offset", "hash", "mangled", "demangled"])
        for idx, sec, val, h, name, dem in rso["exports"]:
            w.writerow([idx, sec, f"0x{val:08X}", f"0x{h:08X}", name, dem])

    with (OUT_DIR / "rso_imports.csv").open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["index", "value", "rel_offset", "mangled", "demangled"])
        for idx, val, rel, name, dem in rso["imports"]:
            w.writerow([idx, f"0x{val:08X}", f"0x{rel:08X}", name, dem])

    print(f"Wrote analysis to {OUT_DIR}:")
    print(f"  SEL exports: {len(sel['exports'])}")
    print(f"  RSO exports: {len(rso['exports'])}")
    print(f"  RSO imports: {len(rso['imports'])}")


if __name__ == "__main__":
    main()
