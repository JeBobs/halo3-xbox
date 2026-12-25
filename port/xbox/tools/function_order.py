#!/usr/bin/env python3
"""function_order.py <halo3.map> <function-order.txt> <trace>...: the functions that ran in the emulator, added to the link's
order file. That file puts the code games use together at the front of the program (build/link-xbox-rxdk.py), and the
game's own functions it does not name leave the console's memory until they run (lent_range.py, src/nx_pager.c).

A trace is xemu's list of every block of code it translated, once each, so all that ran at all:
    xemu ... -d in_asm -D <trace> -dfilter 0x11000+0x6c0000
What the file names already keeps its place, the functions sampled the most first; the rest follow by address.
(--test: its own check)"""
import bisect
import re
import sys

from lent_range import SYMBOL

BLOCK = re.compile(r"0x([0-9a-f]{8}):")


def seen(lines, trace):
    """the names, as the linker's order file has them, of the program's functions in the trace, by address"""
    symbols = sorted((int(m[2], 16), m[1]) for m in map(SYMBOL.match, lines) if m and m[3])
    starts = [address for address, _ in symbols]
    entry = next(address for address, name in symbols if name == "_mainCRTStartup")
    ran, started = set(), False
    for m in filter(None, map(BLOCK.match, trace)):
        address = int(m[1], 16)
        # (the console's own start-up runs at these addresses before the program is there)
        started = started or address == entry
        if started:
            ran.add(symbols[bisect.bisect_right(starts, address) - 1])
    return [name[1:] if name[0] == "_" else name for _, name in sorted(ran)]


def test():
    lines = """ 0001:00000000       _mainCRTStartup 00001000 f   crt.obj
 0001:00000100       ?ran@@YAXXZ     00001100 f   game.obj
 0001:00000200       _never          00001200 f   game.obj
 0001:00000300       _late           00001300 f i game.obj""".splitlines()
    trace = ["IN: ", "0x00001204:  ", "0x00001000:  ", "OBJD-T: 90", "0x00001310:  ", "0x00001100:  ", "0x00001180:  "]
    assert seen(lines, trace) == ["mainCRTStartup", "?ran@@YAXXZ", "late"]
    print("function_order: ok")


def main(map_path, order_path, *traces):
    lines = open(map_path, errors="replace").read().splitlines()
    order = open(order_path).read().split("\n")
    order = list(dict.fromkeys(name for name in order if name))
    known, before = set(order), len(order)
    for path in traces:
        with open(path, errors="replace") as trace:
            new = [name for name in seen(lines, trace) if name not in known]
        known.update(new)
        order += new
        print(f"{path}: {len(new)} functions more")
    with open(order_path, "w", newline="\n") as f:
        f.write("\n".join(order) + "\n")
    print(f"{order_path}: {before} functions before, {len(order)} now")


if __name__ == "__main__":
    test() if sys.argv[1:] == ["--test"] else main(*sys.argv[1:])
