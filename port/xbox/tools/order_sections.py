#!/usr/bin/env python3
"""order_sections.py <objects.rsp> <function-order.txt>: which part of the program each function goes to. The link does
what is left: it sorts a section's parts by what follows the $ of their names, and leaves those of one name as they come
(a file's together), so each function's own section (-ffunction-sections) is renamed .text$<its group>. (/order, which
did this until 2026-12-30, places only the functions other files can call: a seventh of the console's time was in static
ones, megabytes from their callers.)

The order file (tools/function_order.py) has a line "# <letter> ..." and that group's functions, for each group: a name
as the compiler has it without a C name's first underscore, a static function's behind its file's (xr_mesh.c;push). What
it does not name follows: x the parts split off the game's functions, y its functions that never ran, z the console
layer's, which stay in memory (lent_range.py). (--test: its own check)"""
import os
import re
import struct
import sys

GAME = re.compile(r"/halo3_(game|bearssl)[.]dir/|/xbe/obj/")


def plain(name):
    return name[1:] if name[:1] == "_" else name


def groups(lines):
    """name -> its group's letter"""
    found, letter = {}, "d"
    for line in map(str.strip, lines):
        if line[:2] == "# ":
            letter = line[2]
        elif line:
            found[line] = letter
    return found


def renamed(data, group):
    """the object file with its functions' sections renamed: group(function) -> a letter"""
    machine, sections, _, symbols_at, symbols, optional, _ = struct.unpack_from("<HHIIIHH", data)
    if machine != 0x14C or not symbols_at:
        return data
    strings = symbols_at + 18 * symbols

    def text(at):
        if data[at:at + 4] == b"\0\0\0\0":
            at = strings + struct.unpack_from("<I", data, at + 4)[0]
            return data[at:data.index(b"\0", at)].decode("latin1")
        return data[at:at + 8].rstrip(b"\0").decode("latin1")

    out = bytearray(data)
    index = 0
    done = set()    # (a section's first function names it)
    while index < symbols:
        at = symbols_at + 18 * index
        section, kind, more = struct.unpack_from("<hHxB", data, at + 12)
        index += 1 + more
        if section <= 0 or kind != 0x20 or section in done:
            continue
        done.add(section)
        header = 20 + optional + 40 * (section - 1)
        name = data[header:header + 8].rstrip(b"\0").decode("latin1")
        if name[:1] == "/":
            at_name = strings + int(name[1:])
            name = data[at_name:data.index(b"\0", at_name)].decode("latin1")
        if name.split("$")[0] == ".text":
            out[header:header + 8] = f".text${group(plain(text(at)))}".encode().ljust(8, b"\0")
    return bytes(out)


def main(objects, order_path):
    with open(order_path) as file:
        order = groups(file)
    with open(objects) as file:
        paths = [line.strip().strip('"') for line in file]
    placed = set()
    for path in paths:
        source = os.path.basename(path).removesuffix(".obj")
        game = GAME.search(path.replace("\\", "/"))

        def group(function):
            for name in (f"{source};{function}", function):
                if name in order:
                    placed.add(name)
                    # (the console layer's stay in memory in every kind of game: not among the pages that do not)
                    return order[name] if game or order[name] in "abc" else "d"
            return "z" if not game else "x" if ".cold." in function else "y"

        with open(path, "rb") as file:
            data = file.read()
        out = renamed(data, group)
        if out != data:
            times = os.stat(path)
            with open(path, "wb") as file:
                file.write(out)
            # (ninja builds again what is newer than its notes)
            os.utime(path, ns=(times.st_atime_ns, times.st_mtime_ns))
    print(f"[rxdk] {len(placed)} of the order file's {len(order)} functions placed")


def test():
    # (one section, .text, with its own symbol and a function's with a long name)
    names = b"_a_long_function\0"
    strings = struct.pack("<I", 4 + len(names)) + names
    own = b".text\0\0\0" + struct.pack("<IhHBB", 0, 1, 0, 3, 1) + bytes(18)
    function = struct.pack("<II", 0, 4) + struct.pack("<IhHBB", 0, 1, 0x20, 3, 0)
    data = struct.pack("<HHIIIHH", 0x14C, 1, 0, 60, 3, 0, 0) + b".text\0\0\0" + bytes(32) + own + function + strings
    order = groups(["# a the busiest", "a_long_function", "# e campaign", "f.c;other"])
    assert order == {"a_long_function": "a", "f.c;other": "e"}
    out = renamed(data, order.get)
    assert out == data[:20] + b".text$a\0" + data[28:] and renamed(out, lambda name: "y")[20:28] == b".text$y\0"
    print("order_sections: ok")


if __name__ == "__main__":
    test() if sys.argv[1:] == ["--test"] else main(*sys.argv[1:3])
