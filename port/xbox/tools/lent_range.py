#!/usr/bin/env python3
"""lent_range.py <halo3.exe> <halo3.map> <objects.rsp> <function-order.txt>: writes into the program (xbox_lent_range,
src/nx_pager.c) which of its zeroed data is its own: the longest run of it without a symbol of a library's. The pager lends
that memory's zeroes to the map's pages, and a library's stays where it is: a device may reach it by its physical address
(the USB drivers'). And which pages of its code can leave memory until they run (xbox_lent_code): those that hold only the
game's own functions (the units of halo3_game, the console's overrides of them and BearSSL's) that the order file, the
functions seen to run, does not name; and, by the same file, those that only one kind of game runs.
(--test: its own check)"""
import os
import re
import struct
import sys
import time

from order_sections import groups, plain

PAGE = 4096
CODE_PAGES = 2048  # LENT_CODE_PAGES, src/nx_pager.c
SYMBOL = re.compile(r"\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+(?:0{8})?([0-9a-f]{8})\s+(?:[fi]\s+)*(\S.*)$")


def symbols_in(lines, begin, end):
    return sorted((int(m[2], 16), m[1], m[3].strip()) for m in map(SYMBOL.match, lines) if m and begin <= int(m[2], 16) < end)


def own_run(lines, begin, end):
    """the longest [first, last] of the program's symbols in [begin, end) with no library's ("lib:object") between"""
    best, first = (0, 0), None
    for address, _, owner in symbols_in(lines, begin, end):
        if ":" in owner:
            first = None
            continue
        first = address if first is None else first
        if address - first > best[1] - best[0]:
            best = (first, address)
    return best


# (the order file's groups whose pages leave the memory while a kind of game plays: campaign's, multiplayer's and the menu's)
KINDS = ("ef", "g")


def cold_pages(lines, begin, end, base, objects, order):
    """three maps, one after the other, of a bit for each 4 KB from base: in [begin, end), and wholly the game's own functions
    that the order file does not name; that only a campaign level runs; that only multiplayer or the menu does"""
    game, other = set(), set()
    for line in objects:
        path = line.strip().strip('"').replace("\\", "/")
        (game if re.search("/halo3_(game|bearssl)[.]dir/|/xbe/obj/", path) else other).add(os.path.basename(path))
    # (a name in two files' groups: the first's, whose pages stay)
    seen = {}
    for name, letter in sorted(groups(order).items(), key=lambda item: item[1]):
        seen.setdefault(name.split(";")[-1], letter)
    game -= other

    def kind(name, owner):
        letter = seen.get(plain(name))
        return -1 if owner not in game else 0 if letter is None else next((i + 1 for i, k in enumerate(KINDS) if letter in k), -1)

    cold = bytearray(len(KINDS) * CODE_PAGES // 8 + CODE_PAGES // 8)
    first, now = begin, -1
    for address, name, owner in symbols_in(lines, begin, end) + [(end, "", "")]:
        new = kind(name, owner) if name else -1
        if new != now:
            if now >= 0:
                for page in range((first - base + PAGE - 1) // PAGE, min((address - base) // PAGE, CODE_PAGES)):
                    cold[now * CODE_PAGES + page >> 3] |= 1 << (page & 7)
            first, now = address, new
    return cold


def open_soon(path, mode):
    """open(), for a program just linked: a virus scanner may still hold it for a moment"""
    for _ in range(20):
        try:
            return open(path, mode)
        except PermissionError:
            time.sleep(0.5)
    return open(path, mode)


def patch(exe, map_path, objects, order):
    with open_soon(exe, "rb") as f:
        data = bytearray(f.read())
    pe, = struct.unpack_from("<I", data, 0x3C)
    count, optional = struct.unpack_from("<H12xH", data, pe + 6)
    base, = struct.unpack_from("<I", data, pe + 24 + 28)
    sections = [struct.unpack_from("<4I", data, pe + 24 + optional + 40 * i + 8) for i in range(count)]
    lines = open(map_path, errors="replace").read().splitlines()
    at = {m[1]: int(m[2], 16) - base for m in map(SYMBOL.match, lines) if m}
    # the section with the most zeroed data (its size in memory past its size in the file)
    size, rva, raw, _ = max(sections, key=lambda s: s[0] - s[2])
    begin, end = own_run(lines, base + rva + raw, base + rva + size)
    if end - begin < 1 << 20:
        raise SystemExit(f"ERROR: no run of the program's own zeroed data in {map_path}: {begin:08x}-{end:08x}")
    # (the first section is the code)
    size, rva, _, _ = min(sections, key=lambda s: s[1])
    cold = cold_pages(lines, base + rva, base + rva + size, base, open(objects), open(order))
    for symbol, empty, value in (("_xbox_lent_range", struct.pack("<2I", 1, 1), struct.pack("<2I", begin, end)),
                                 ("_xbox_lent_code", b"\1" + bytes(len(cold) - 1), cold)):
        offset = next(at[symbol] - s[1] + s[3] for s in sections if s[1] <= at[symbol] < s[1] + s[2])
        if data[offset:offset + len(empty)] != empty:
            raise SystemExit(f"ERROR: {symbol} is not where the map says")
        data[offset:offset + len(empty)] = value
    with open_soon(exe, "r+b") as f:
        f.write(data)
    size = CODE_PAGES // 8
    never, campaign, others = (int.from_bytes(cold[i * size:][:size], "little").bit_count() * PAGE >> 10 for i in range(3))
    print(f"[rxdk] the program's own zeroed data: {begin:08x}-{end:08x} ({(end - begin) >> 10} KB); whole pages of the game's "
          f"code not seen to run: {never} KB, that only campaign runs: {campaign} KB, only multiplayer or the menu: {others} KB")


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
    code = """ 0001:00000000       _seen      00011000 f   game.obj
 0001:00000100       _cold      00011100 f   game.obj
 0001:00000200       ?colder@@YAXXZ 00012200 f i game.obj
 0001:00000300       _layer     00014300 f   nx.obj
 0001:00000400       _last      00014400 f   game.obj""".splitlines()
    objects = ['"a\\halo3_game.dir\\game.obj"', '"a\\halo3_xbox.dir\\nx.obj"']
    # (0x12000 and 0x13000 are cold's and colder's alone, 0x15000 last's)
    order = ["# a", "other.c;seen", "# e", "last"]
    never, campaign, others = (cold_pages(code, 0x11000, 0x16000, 0x10000, objects, order)[i * CODE_PAGES // 8] for i in range(3))
    assert (never, campaign, others) == (0b001100, 0b100000, 0)
    print("lent_range: ok")


if __name__ == "__main__":
    test() if sys.argv[1:] == ["--test"] else patch(*sys.argv[1:5])
