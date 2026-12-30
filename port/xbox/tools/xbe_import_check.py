#!/usr/bin/env python3
"""xbe_import_check.py <halo3.exe> <halo3.map>

Every pointer the linker makes for a function that is declared as imported but defined in the program itself
(__imp__name; the game's headers declare the C library that way) must lead to code or data of the program.
lld's /opt:ref does not follow these pointers: a function reached only through one is left out and its pointer
holds the image's base address, so the first call runs the program's own header. (Build 94 shipped with four such
pointers, iswalpha, iswspace, wcstol and wcstoul: the first text with a <tag> in it stopped the console.)
The RXDK's link has no such rule; run this by hand on the linker's program and map after changing the link's options.

Exit status 1 and the names on standard output when a pointer leads nowhere."""
import re
import struct
import sys


def main():
    image = open(sys.argv[1], "rb").read()
    header = struct.unpack_from("<I", image, 0x3C)[0]
    sections = struct.unpack_from("<H", image, header + 6)[0]
    optional = struct.unpack_from("<H", image, header + 20)[0]
    base = struct.unpack_from("<I", image, header + 24 + 28)[0]
    table = []
    for index in range(sections):
        size, address, raw_size, raw = struct.unpack_from("<IIII", image, header + 24 + optional + 40 * index + 8)
        table.append((base + address, max(size, raw_size), raw, raw_size))

    def read(address):
        for start, size, raw, raw_size in table:
            if start <= address < start + size and address - start + 4 <= raw_size:
                return struct.unpack_from("<I", image, raw + address - start)[0]
        return None

    checked, empty = 0, []
    for line in open(sys.argv[2], errors="replace"):
        match = re.match(r"\s*[0-9a-f]{4}:[0-9a-f]{8}\s+__imp_(\S+)\s+([0-9a-f]{8,16})\s*(.*)$", line)
        if not match or "xboxkrnl" in match.group(3):  # (the kernel's are filled in when the program is loaded)
            continue
        checked += 1
        value = read(int(match.group(2), 16))
        if value is None or not any(start <= value < start + size for start, size, _, _ in table):
            empty.append("%s (%s)" % (match.group(1), "no value" if value is None else "%08x" % value))
    if not checked:
        print("import pointers: none found in the map file; the check cannot tell")
        return 1
    if empty:
        print("import pointers: %d of %d lead nowhere: %s" % (len(empty), checked, ", ".join(sorted(empty))))
        return 1
    print("import pointers: all %d lead into the program" % checked)
    return 0


sys.exit(main())
