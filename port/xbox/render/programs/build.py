#!/usr/bin/env python3
"""Compiles the renderer's NV2A vertex programs (*.vp, NV_vertex_program text) to the tables the renderer includes
(*.inl, four words an instruction), with the RXDK's xsasm, whose optimizer pairs what the GPU can do in one
instruction. The tables are checked in: run this only when a program changes.

    python port/xbox/render/programs/build.py [name.vp ...]      (all of them without a name)
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
XSASM = os.path.join(os.environ.get("RXDK_LIBS", r"C:\Program Files (x86)\RXDK\xbox"), "bin", "xsasm.exe")
INPUTS = {"OPOS": 0, "WGHT": 1, "NRML": 2, "COL0": 3, "COL1": 4, "FOGC": 5, "TEX0": 9, "TEX1": 10, "TEX2": 11, "TEX3": 12}
OUTPUTS = {"HPOS": "oPos", "COL0": "oD0", "COL1": "oD1", "FOGC": "oFog", "TEX0": "oT0", "TEX1": "oT1", "TEX2": "oT2",
           "TEX3": "oT3"}
NAMES = {"EXP": "expp", "LOG": "logp"}


def translate(text):
    """The program as xsasm reads it: Direct3D's register names (the constants are numbered as
    Direct3D does already: c[0] is the GPU's 96th)."""
    out = ["xvs.1.1", "#pragma screenspace"]
    for line in text.splitlines():
        line = line.split("#")[0].strip()
        if not line or line.startswith("!!") or line == "END":
            continue
        name, rest = line.rstrip(";").split(None, 1)
        rest = re.sub(r"v\[(\w+)\]", lambda m: f"v{INPUTS.get(m[1], m[1])}", rest)
        rest = re.sub(r"o\[(\w+)\]", lambda m: OUTPUTS[m[1]], rest)
        rest = re.sub(r"c\[(-?\d+)\]", r"c\1", rest)
        rest = re.sub(r"\bR(\d+)", r"r\1", rest).replace("A0", "a0")
        if name == "ARL":
            name = "mov"
        out.append(f"{NAMES.get(name, name.lower())} {rest}")
    return "\n".join(out) + "\n"


def assemble(path):
    with tempfile.TemporaryDirectory() as work:
        source, code = os.path.join(work, "p.vsh"), os.path.join(work, "p.xvu")
        with open(path, encoding="utf-8") as f, open(source, "w") as g:
            g.write(translate(f.read()))
        run = subprocess.run([XSASM, "/nologo", source, code], capture_output=True, text=True)
        if run.returncode or not os.path.exists(code):
            raise SystemExit(f"build.py: {os.path.basename(path)}: {run.stdout}{run.stderr}")
        data = open(code, "rb").read()
    # (a word of version and count, then the instructions)
    words = struct.unpack(f"<{len(data) // 4}I", data)
    count = words[0] >> 16
    if len(words) != 1 + 4 * count:
        raise SystemExit(f"build.py: {os.path.basename(path)}: {len(words)} words for {count} instructions")
    return [words[1 + 4 * k:5 + 4 * k] for k in range(count)]


def main():
    names = sys.argv[1:] or sorted(n for n in os.listdir(HERE) if n.endswith(".vp"))
    for name in names:
        table = name[:-3] + ".inl"
        code = assemble(os.path.join(HERE, name))
        with open(os.path.join(HERE, table), "w", newline="\n") as f:
            f.write(f"/* {table}: generated from {name} by port/xbox/render/programs/build.py. Do not edit. */\n")
            f.writelines("".join(f"0x{word:08x}, " for word in line).rstrip() + "\n" for line in code)
        print(f"build.py: {table}: {len(code)} instructions")


if __name__ == "__main__":
    main()
