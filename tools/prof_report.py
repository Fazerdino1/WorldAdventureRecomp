#!/usr/bin/env python3
"""Resolve swa_profile.txt (written with SWA_PROFILE=1) into a per-function / per-library report."""
import bisect
import collections
import subprocess
import sys

prof = sys.argv[1] if len(sys.argv) > 1 else "swa_profile.txt"
top = int(sys.argv[2]) if len(sys.argv) > 2 else 40

maps, samples = [], []
for line in open(prof):
    tag, rest = line[0], line[2:].rstrip("\n")
    if tag == "M":
        parts = rest.split(None, 5)
        lo, hi = (int(x, 16) for x in parts[0].split("-"))
        maps.append((lo, hi, int(parts[2], 16), parts[5] if len(parts) > 5 else "[anon]"))
    elif tag == "S":
        a, c = rest.split()
        samples.append((int(a, 16), int(c)))

total = sum(c for _, c in samples)
symcache = {}


def symbols(path):
    if path not in symcache:
        syms = []
        try:
            out = subprocess.run(["nm", "-C", "--defined-only", path], capture_output=True, text=True).stdout
            if not out.strip():
                out = subprocess.run(["nm", "-C", "-D", "--defined-only", path], capture_output=True, text=True).stdout
            for l in out.splitlines():
                p = l.split(None, 2)
                if len(p) == 3 and p[1] in "tTwW":
                    syms.append((int(p[0], 16), p[2]))
        except OSError:
            pass
        syms.sort()
        symcache[path] = ([s[0] for s in syms], [s[1] for s in syms])
    return symcache[path]


def is_exec(path):
    try:
        with open(path, "rb") as f:
            hdr = f.read(18)
        return hdr[:4] == b"\x7fELF" and int.from_bytes(hdr[16:18], "little") == 2  # ET_EXEC
    except OSError:
        return False


by_func, by_lib = collections.Counter(), collections.Counter()
for addr, c in samples:
    lib, name = "?", "?"
    for lo, hi, off, path in maps:
        if lo <= addr < hi:
            lib = path.rsplit("/", 1)[-1]
            # non-PIE executables use absolute addresses; shared objects / PIE: file offset == link address
            rel = addr if is_exec(path) else addr - lo + off
            keys, names = symbols(path) if path.startswith("/") else ([], [])
            i = bisect.bisect_right(keys, rel) - 1
            name = names[i] if i >= 0 else f"{lib}+{rel:x}"
            break
    by_func[(lib, name)] += c
    by_lib[lib] += c

print(f"total samples: {total}")
print("\n== by library")
for lib, c in by_lib.most_common(12):
    print(f"{100.0 * c / total:6.2f}%  {lib}")
print(f"\n== top {top} functions (self time)")
for (lib, name), c in by_func.most_common(top):
    print(f"{100.0 * c / total:6.2f}%  {name[:110]}  [{lib}]")
