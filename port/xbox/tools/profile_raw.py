#!/usr/bin/env python3
"""profile_raw.py <halo3.map> <out.profraw> <host:port of xemu's monitor>: the compiler's profile, read out of the memory
of the emulated console that runs the program built to record one; the console stops for it.

    cmake -S port/build -B build-xbox-profile ... -DHALO3_XBOX_PROFILE=generate, and the build as always
    xemu ... -monitor tcp:127.0.0.1:4444,server,nowait     (128 MB: the tables are 4 MB)
    python port/xbox/tools/profile_raw.py build-xbox-profile/xbe/link/halo3.map level.profraw 127.0.0.1:4444
    llvm-profdata merge -sparse -o port/xbox/build/halo3.profdata *.profraw

The program has no code of its own for this: LLVM's raw profile (version 10, compiler-rt's InstrProfData.inc) is a header
and three tables of the program's as they lie in memory. (--test: its own check)"""
import os
import re
import socket
import struct
import sys
import tempfile
import time

SYMBOL = re.compile(r"^ \w{4}:\w{8}\s+_?(h3prof_\w+)\s+(\w{8})", re.M)
MAGIC = 0xFF6C70726F665281     # (\377 l p r o f R \201: a program of 32 bits)
VERSION = 10 | 1 << 56         # (the compiler's own counters, not the source's)
FUNCTION = 48                  # (a function's record)


def tables(map_text):
    """name -> (address, bytes), without the 8 bytes that mark each table's start"""
    at = {name: int(address, 16) for name, address in SYMBOL.findall(map_text)}
    return {name: (at[f"h3prof_{name}_a"] + 8, at[f"h3prof_{name}_z"] - at[f"h3prof_{name}_a"] - 8)
            for name in ("data", "counters", "names")}


def raw(where, data, counters, names):
    if len(data) % FUNCTION or len(counters) % 8:
        raise SystemExit(f"tables of {len(data)} and {len(counters)} bytes: another version of the compiler's profile?")
    start = where["data"][0]
    header = struct.pack("<16Q", MAGIC, VERSION, 0, len(data) // FUNCTION, 0, len(counters) // 8, 0, 0, 0, len(names),
                         where["counters"][0] - start & 0xFFFFFFFF, -start & 0xFFFFFFFF, where["names"][0], 0, 0, 2)
    return header + data + counters + names + bytes(-len(names) % 8)


def read_memory(monitor, where):
    host, port = monitor.rsplit(":", 1)
    found = {}
    with tempfile.TemporaryDirectory() as folder, socket.create_connection((host, int(port)), 5) as link:
        link.sendall(b"stop\n")
        for name, (address, size) in where.items():
            path = os.path.join(folder, name)
            link.sendall(f'memsave {address:#x} {size} "{path}"\n'.replace("\\", "/").encode())
            for _ in range(100):
                time.sleep(0.1)
                if os.path.exists(path) and os.path.getsize(path) == size:
                    break
            else:
                raise SystemExit(f"the emulator did not write {name} ({size} bytes)")
            with open(path, "rb") as file:
                found[name] = file.read()
        link.sendall(b"cont\n")
        time.sleep(0.2)
    return found


def test():
    where = tables("".join(f" 000c:00000000       _h3prof_{name}_{end}  {address:08x}     nx_profile.c.obj\n"
                           for name, start, stop in (("counters", 0x1000, 0x1018), ("data", 0x2000, 0x2038), ("names", 0x3000, 0x300D))
                           for end, address in (("a", start), ("z", stop))))
    assert where == {"data": (0x2008, 48), "counters": (0x1008, 16), "names": (0x3008, 5)}
    out = raw(where, bytes(48), struct.pack("<2Q", 7, 0), b"abcde")
    assert len(out) == 128 + 48 + 16 + 8 and struct.unpack_from("<16Q", out)[3:6] == (1, 0, 2)
    print("profile_raw: ok")


def main(map_path, out_path, monitor):
    with open(map_path, errors="replace") as file:
        where = tables(file.read())
    out = raw(where, **read_memory(monitor, where))
    with open(out_path, "wb") as file:
        file.write(out)
    size = where["counters"][1]
    ran = sum(1 for (count,) in struct.iter_unpack("<Q", out[128 + where["data"][1]:][:size]) if count)
    print(f"{out_path}: {where['data'][1] // FUNCTION} functions, {ran} of {size // 8} ways ran")


if __name__ == "__main__":
    test() if sys.argv[1:] == ["--test"] else main(*sys.argv[1:4])
