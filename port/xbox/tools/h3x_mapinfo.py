#!/usr/bin/env python3
"""The menus' map list (maps/info/*.mapinfo and halo3.campaign) in the console's byte order.

    h3x_mapinfo.py <retail file or folder> <out folder>
    h3x_mapinfo.py --check <retail file or folder>      (each turned, read again)

The game reads either order: the first chunk of these "blf" files says theirs (network_blf.cpp, levels.cpp). The end
chunk's signature is of the retail bytes and stays as it is: the console checks none (security_functions.cpp).
"""
import glob
import os
import struct
import sys


def convert(data):
    """levels.cpp s_levels_map_source ('levl') or s_levels_campaign_source ('cmpn'), between '_blf' and '_eof'."""
    out, at, seen = bytearray(data), 0, []

    def swap(place, layout):
        values = struct.unpack_from(">" + layout, data, place)
        struct.pack_into("<" + layout, out, place, *values)
        return values

    while at < len(data):
        kind, size, _, _ = swap(at, "4sI2h")
        out[at:at + 4] = data[at:at + 4][::-1]
        body = at + 12
        if kind == b"_blf":
            if swap(body, "H") != (0xFFFE,):
                raise ValueError("not a file of the Xbox 360's byte order")
        elif kind == b"levl" and size == 19792:
            swap(body, "2I1920H")               # identity, flags, 12 names of 32, 12 descriptions of 128
            swap(body + 8 + 3840 + 512, "2I")   # (two file names) presence, order
            for i in range(4):                  # (players, teams) the places to start from
                swap(body + 4388 + i * 3848 + 2, "H")       # (after two bytes, visible and flags, that stay: no "x" in
                swap(body + 4388 + i * 3848 + 8, "1920H")   # a layout, pack_into writes zeros for it)
        elif kind == b"cmpn" and size == 4888:
            swap(body, "2I2304H64I")            # identity, flags, 12 names of 64, 12 descriptions, the maps
        elif kind == b"_eof" and size == 273:
            swap(body, "I")
        else:
            raise ValueError(f"a chunk this does not know: {kind}, {size} bytes")
        seen.append(kind)
        at += size
    if at != len(data) or len(seen) != 3 or seen[0] != b"_blf" or seen[2] != b"_eof":
        raise ValueError(f"not a map's information: {seen}")
    return bytes(out)


def check(path, data):
    made = convert(data)
    body, campaign = 48 + 12, path.lower().endswith(".campaign")
    text = lambda b, order, at, n: b[at:at + n * 2].decode("utf-16-" + order).split("\0")[0]
    names = [(body + 8 + i * n * 2, n) for n in [64 if campaign else 32] for i in range(12)]
    if not campaign:
        names += [(body + 4388 + k * 3848 + 8 + i * 64, 32) for k in range(4) for i in range(12)]
        assert all(made[body + at:body + at + 2] == data[body + at:body + at + 2] for at in range(4388, 19780, 3848)), path
        assert made[body + 3848:body + 4360] == data[body + 3848:body + 4360] and made[body + 3848:body + 3849].isalnum(), path
    assert made[:4] == b"flb_" and struct.unpack_from("<H", made, 12)[0] == 0xFFFE, path
    assert all(text(made, "le", *at) == text(data, "be", *at) for at in names) and text(made, "le", *names[0]), path
    assert struct.unpack_from("<I", made, len(made) - 261)[0] == len(made) - 273, path
    starts = [] if campaign else [text(made, "le", body + 4388 + k * 3848 + 8, 32) for k in range(4) if made[body + 4388 + k * 3848]]
    print(f"{os.path.basename(path)}: {struct.unpack_from('<I', made, body)[0]}, {text(made, 'le', *names[0])} {starts or ''}")


def main():
    checking = sys.argv[1:2] == ["--check"]
    source, out = (sys.argv[2], None) if checking else sys.argv[1:]
    paths = sorted(glob.glob(os.path.join(source, "*.mapinfo")) + glob.glob(os.path.join(source, "*.campaign"))) \
        if os.path.isdir(source) else [source]
    for path in paths:
        with open(path, "rb") as f:
            data = f.read()
        if checking:
            check(path, data)
        else:
            os.makedirs(out, exist_ok=True)
            with open(os.path.join(out, os.path.basename(path)), "wb") as f:
                f.write(convert(data))


if __name__ == "__main__":
    main()
