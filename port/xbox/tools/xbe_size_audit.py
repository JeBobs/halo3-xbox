#!/usr/bin/env python3
"""Audit XBE section sizes, virtual RAM footprint, and largest .bss/.text symbols.

Usage:
  python port/xbox/tools/xbe_size_audit.py <default.xbe> [halo3.map]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

IMAGEBLD_DEFAULT = r"C:\Program Files (x86)\RXDK\xbox\bin\imagebld.exe"


def find_imagebld() -> str:
    rxdk = os.environ.get("RXDK_LIBS", r"C:\Program Files (x86)\RXDK\xbox")
    cand = Path(rxdk.rstrip("\\/")) / "bin" / "imagebld.exe"
    if cand.is_file():
        return str(cand)
    return IMAGEBLD_DEFAULT


def dump_sections(xbe: Path) -> None:
    imagebld = find_imagebld()
    res = subprocess.run([imagebld, "/DUMP", str(xbe)], capture_output=True, text=True)
    if res.returncode != 0:
        raise SystemExit(f"imagebld /DUMP failed: {res.stderr}")
    text = res.stdout
    m_img = re.search(r"([0-9A-Fa-f]+)\s+size of image", text)
    disk_bytes = xbe.stat().st_size
    virt_bytes = int(m_img.group(1), 16) if m_img else 0
    print(f"XBE: {xbe}")
    print(f"  Disk size:    {disk_bytes:>12,} bytes ({disk_bytes / (1024 * 1024):.2f} MB)")
    print(f"  Virtual size: {virt_bytes:>12,} bytes ({virt_bytes / (1024 * 1024):.2f} MB)")
    print()
    print(f"  {'Section':<10} {'Virtual':>12} {'Raw':>12} {'BSS (V-R)':>12}")
    print(f"  {'-' * 10} {'-' * 12} {'-' * 12} {'-' * 12}")
    pat = re.compile(
        r"SECTION HEADER #\d+\s+(\S+)\s+[0-9A-Fa-f]+\s+virtual address\s+"
        r"([0-9A-Fa-f]+)\s+virtual size\s+[0-9A-Fa-f]+\s+file pointer to raw data\s+"
        r"([0-9A-Fa-f]+)\s+size of raw data",
        re.MULTILINE,
    )
    total_v = total_r = 0
    for m in pat.finditer(text):
        name = m.group(1)
        vs = int(m.group(2), 16)
        rs = int(m.group(3), 16)
        bss = max(0, vs - rs)
        total_v += vs
        total_r += rs
        print(f"  {name:<10} {vs:>12,} {rs:>12,} {bss:>12,}")
    print(f"  {'TOTAL':<10} {total_v:>12,} {total_r:>12,} {max(0, total_v - total_r):>12,}")


def dump_top_bss(map_file: Path, count: int) -> None:
    lines = map_file.read_text(encoding="utf-8", errors="ignore").splitlines()
    data_secs: set[int] = set()
    bss_start: dict[int, int] = {}
    for line in lines:
        m = re.match(r"\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+[0-9a-fA-F]+H\s+(\S+)\s+(\S+)", line)
        if not m:
            if "Publics by Value" in line:
                break
            continue
        sec = int(m.group(1), 16)
        off = int(m.group(2), 16)
        name = m.group(3)
        if name in (".data", ".bss"):
            data_secs.add(sec)
        if name == ".bss" and sec not in bss_start:
            bss_start[sec] = off
    if not data_secs:
        print("\nCould not detect .data/.bss section in map file.")
        return

    syms = []
    prev = None
    for line in lines:
        m = re.match(r"\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+(\S+)\s+([0-9a-fA-F]{8})\s+(.*)", line)
        if not m:
            continue
        sec = int(m.group(1), 16)
        off = int(m.group(2), 16)
        name = m.group(3)
        va = int(m.group(4), 16)
        obj = m.group(5).strip()
        if prev and prev[0] == sec:
            gap = va - prev[3]
            if 0 < gap < 64 * 1024 * 1024:
                syms.append((gap, prev[0], prev[1], prev[2], prev[4]))
        prev = (sec, off, name, va, obj)

    data_syms = sorted((s for s in syms if s[1] in data_secs), reverse=True)[:count]
    sec_label = ", ".join(str(s) for s in sorted(data_secs))
    if data_syms:
        print(f"\nTop {count} largest .data/.bss symbols (section {sec_label}):")
        for sz, sec, off, name, obj in data_syms:
            kind = "bss " if sec in bss_start and off >= bss_start[sec] else "data"
            print(f"  {sz:>10,}  [{kind}] {name[:48]:<48}  {obj[:36]}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("xbe", help="Path to default.xbe")
    ap.add_argument("map", nargs="?", help="Optional path to halo3.map")
    ap.add_argument("--top", type=int, default=15)
    args = ap.parse_args()

    dump_sections(Path(args.xbe))
    if args.map and Path(args.map).is_file():
        dump_top_bss(Path(args.map), args.top)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
