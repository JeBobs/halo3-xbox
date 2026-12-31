#!/usr/bin/env python3
"""Preflight checker for Phase 2 (moving halo3-xbox from NXDK to RXDK).

Checks %RXDK_LIBS% (default: C:\\Program Files (x86)\\RXDK\\xbox\\), required
headers and static libraries, and host toolchain binaries (clang, clang++,
lld-link, cxbe).
"""

from __future__ import annotations

import os
import shutil
import sys
from pathlib import Path

REQUIRED_HEADERS = (
    "xtl.h",
    "d3d8.h",
    "xgraphics.h",
    "dsound.h",
    "winsockx.h",
)

REQUIRED_LIBS = (
    "d3d8.lib",
    "xgraphics.lib",
    "xapilib.lib",
    "dsound.lib",
    "xonline.lib",
    "libcmt.lib",
    "xboxkrnl.lib",
)

OPTIONAL_TOOLS = ("clang", "clang++", "lld-link", "cxbe")


def check_item(label: str, ok: bool, detail: str) -> None:
    status = "PASS" if ok else "FAIL"
    print(f"[{status}] {label}: {detail}")


def main() -> int:
    rxdk_env = os.environ.get("RXDK_LIBS", r"C:\Program Files (x86)\RXDK\xbox\\")
    rxdk_root = Path(rxdk_env)
    inc_dir = rxdk_root / "include"
    lib_dir = rxdk_root / "lib"

    print(f"RXDK preflight root: {rxdk_root}")
    failures = 0

    root_ok = rxdk_root.is_dir()
    check_item("RXDK_LIBS dir", root_ok, str(rxdk_root))
    if not root_ok:
        failures += 1

    print("\nHeaders:")
    # (the kit's file names have capitals: String.h, XTL.h)
    present = {p.relative_to(inc_dir).as_posix().lower() for p in inc_dir.rglob("*")}
    for hdr in REQUIRED_HEADERS:
        p = inc_dir / hdr
        ok = hdr.lower() in present
        check_item(f"include/{hdr}", ok, str(p) if ok else "MISSING")
        if not ok:
            failures += 1

    print("\nLibraries:")
    for lib in REQUIRED_LIBS:
        p = lib_dir / lib
        ok = p.is_file()
        size = f" ({p.stat().st_size:,} bytes)" if ok else " MISSING"
        check_item(f"lib/{lib}", ok, f"{p}{size}" if ok else "MISSING")
        if not ok:
            failures += 1

    print("\nToolchain:")
    for tool in OPTIONAL_TOOLS:
        found = shutil.which(tool)
        if tool == "cxbe" and not found:
            imagebld = rxdk_root / "bin" / "imagebld.exe"
            if imagebld.is_file():
                check_item("imagebld.exe", True, f"{imagebld} (RXDK PE -> XBE builder)")
                continue
            # cxbe is often shipped outside PATH (e.g. OXDK/nxdk tools dir).
            print(f"[WARN] {tool}: not on PATH (needed for PE -> XBE conversion)")
            continue
        ok = found is not None
        check_item(tool, ok, found if found else "not found on PATH")
        if not ok:
            failures += 1

    print("\nSummary:", "READY for Phase 2 RXDK bring-up" if failures == 0 else f"{failures} missing requirement(s)")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
