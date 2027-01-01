"""h3x_cc.py: builds the converter's small native libraries (h3x_*.c, h3x_order.cpp) with the compiler this computer
has: cc, gcc or clang. (Windows has no cc of its own; the port itself is built with LLVM's clang.)"""
import os
import shutil
import subprocess
import sys


def build(out, sources, options=(), also=()):
    """out, made if it is not there or older than its sources (or the files `also` names, which they include).
    OSError or CalledProcessError if it cannot be."""
    if os.path.exists(out) and not any(os.path.getmtime(s) > os.path.getmtime(out)
                                       for s in [*sources, *also] if os.path.exists(s)):
        return out
    names = ("c++", "g++", "clang++") if sources[0].endswith(".cpp") else ("cc", "gcc", "clang")
    compiler = next(filter(None, map(shutil.which, names)), None)
    if not compiler:
        raise FileNotFoundError(f"no compiler to build {os.path.basename(sources[0])} with: none of {', '.join(names)} "
                                "is on the PATH (Windows: https://releases.llvm.org has clang)")
    # (-static: no gcc library beside the DLL. Every float operation rounds by itself, so that every computer writes the
    # same bytes)
    system = (["-static"], []) if sys.platform == "win32" else (["-fPIC"], ["-lm"])
    subprocess.run([compiler, "-O2", "-ffp-contract=off", "-shared", *system[0], *options, "-o", out, *sources, *system[1]],
                   check=True)
    return out
