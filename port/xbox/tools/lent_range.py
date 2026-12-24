#!/usr/bin/env python3
"""lent_range.py <halo3.exe> <halo3.map>: writes into the program (xbox_lent_range, src/nx_pager.c) which of its zeroed
data is its own: the longest run of it without a symbol of a library's. The pager lends that memory's zeroes to the
map's pages, and a library's stays where it is: a device may reach it by its physical address (the USB drivers'). (--test: its own check)"""
import re
import struct
import sys
import time

SYMBOL = re.compile(r"\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{8})\s+(?:[fi]\s+)*(\S.*)$")


def own_run(lines, begin, end):
    """the longest [first, last] of the program's symbols in [begin, end) with no library's ("lib:object") between"""
    symbols = sorted((int(m[2], 16), ":" in m[3]) for m in map(SYMBOL.match, lines) if m and begin <= int(m[2], 16) < end)
    best, first = (0, 0), None
    for address, library in symbols:
        if library:
            first = None
            continue
        first = address if first is None else first
        if address - first > best[1] - best[0]:
            best = (first, address)
    return best


def open_soon(path, mode):
    """open(), for a program just linked: a virus scanner may still hold it for a moment"""
    for _ in range(20):
        try:
            return open(path, mode)
        except PermissionError:
            time.sleep(0.5)
    return open(path, mode)


def patch(exe, map_path):
    with open_soon(exe, "rb") as f:
        data = bytearray(f.read())
    pe, = struct.unpack_from("<I", data, 0x3C)
    count, optional = struct.unpack_from("<H12xH", data, pe + 6)
    base, = struct.unpack_from("<I", data, pe + 24 + 28)
    sections = [struct.unpack_from("<4I", data, pe + 24 + optional + 40 * i + 8) for i in range(count)]
    lines = open(map_path, errors="replace").read().splitlines()
    at = next(int(m[2], 16) for m in map(SYMBOL.match, lines) if m and m[1] == "_xbox_lent_range")
    # the section with the most zeroed data (its size in memory past its size in the file)
    size, rva, raw, _ = max(sections, key=lambda s: s[0] - s[2])
    begin, end = own_run(lines, base + rva + raw, base + rva + size)
    if end - begin < 1 << 20:
        raise SystemExit(f"ERROR: no run of the program's own zeroed data in {map_path}: {begin:08x}-{end:08x}")
    offset = next(at - base - s[1] + s[3] for s in sections if s[1] <= at - base < s[1] + s[2])
    if struct.unpack_from("<2I", data, offset) != (1, 1):
        raise SystemExit("ERROR: xbox_lent_range is not where the map says")
    struct.pack_into("<2I", data, offset, begin, end)
    with open_soon(exe, "r+b") as f:
        f.write(data)
    print(f"[rxdk] the program's own zeroed data: {begin:08x}-{end:08x} ({(end - begin) >> 10} KB)")


def test():
    text = """ 0003:00000000       _raw_data   00001000     game.obj
 0003:00001000       _usb_small  00002000     xapilib:usb.obj
 0003:00001100       _first      00002100     game.obj
 0003:00001200       ?code@@YAXXZ 00002200 f   other.obj
 0003:00001f00       _last       00002f00     game.obj
 0003:00002000       _usb_list   00003000     xapilib:ohcd.obj
 0003:00002100       _after      00003100     crt.obj""".splitlines()
    assert own_run(text, 0x2000, 0x4000) == (0x2100, 0x2F00)
    assert own_run(text, 0x3000, 0x4000) == (0x0, 0x0)
    print("lent_range: ok")


if __name__ == "__main__":
    test() if sys.argv[1:] == ["--test"] else patch(*sys.argv[1:3])
