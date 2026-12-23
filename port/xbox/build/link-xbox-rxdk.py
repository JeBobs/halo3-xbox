#!/usr/bin/env python3
"""
Native Windows RXDK linker for halo3-xbox.

Links RXDK-compiled halo3_xbox (+ halo3_bearssl) objects against stock
Xbox XDK 5849 libraries (using xonline.lib, NEVER xonlineS.lib) via
lld-link, checks SSE global alignment, and converts PE -> default.xbe
with RXDK's imagebld.exe + port/xbox/tools/xbe_flags.py.

Usage:
  python port/xbox/build/link-xbox-rxdk.py --build-dir build-xbox-rxdk --smoke
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys
from pathlib import Path

RXDK_LIBS_DEFAULT = r"C:\Program Files (x86)\RXDK\xbox"

# NEVER replace xonline.lib with xonlineS.lib: the secure library silently
# drops traffic to untrusted PC hosts (UDP logs, RemoteControl, System Link).
RXDK_LINK_LIBS_RELEASE = [
    "libcmt.lib",
    "oldnames.lib",
    "xapilib.lib",
    "d3d8.lib",
    "d3dx8.lib",
    "xgraphics.lib",
    "dsound.lib",
    "xonline.lib",
    "xboxkrnl.lib",
]

RXDK_LINK_LIBS_DEBUG = [
    "libcmtd.lib",
    "oldnames.lib",
    "xapilibd.lib",
    "d3d8d.lib",
    "d3dx8d.lib",
    "xgraphicsd.lib",
    "dsoundd.lib",
    "xonlined.lib",
    "xboxkrnl.lib",
]

KERNEL_ALTERNATES = [
    "/alternatename:__imp__HalReturnToFirmware=__imp__HalReturnToFirmware@4",
    "/alternatename:__imp__HalWriteSMBusValue=__imp__HalWriteSMBusValue@16",
    "/alternatename:__imp__HalReadSMBusValue=__imp__HalReadSMBusValue@16",
    "/alternatename:__imp__IoCreateSymbolicLink=__imp__IoCreateSymbolicLink@8",
    "/alternatename:__imp__IoDeleteSymbolicLink=__imp__IoDeleteSymbolicLink@4",
]


def find_linker(explicit: str | None) -> tuple[str, bool]:
    """Return (linker_path, is_lld). Prefers MSVC x86 link.exe on Windows."""
    if explicit:
        return explicit, "lld-link" in Path(explicit).name.lower()
    patterns = [
        r"C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x86\link.exe",
        r"C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\HostX64\x86\link.exe",
        r"C:\Program Files (x86)\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x86\link.exe",
        r"C:\Program Files (x86)\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx86\x86\link.exe",
    ]
    matches: list[str] = []
    for pat in patterns:
        matches.extend(glob.glob(pat))
    if matches:
        matches.sort(reverse=True)
        return matches[0], False
    which_lld = shutil.which("lld-link")
    if which_lld:
        return which_lld, True
    raise SystemExit("ERROR: neither MSVC link.exe nor lld-link found")


def find_rxdk(explicit: str | None) -> Path:
    candidates = [explicit, os.environ.get("RXDK_LIBS"), RXDK_LIBS_DEFAULT]
    for c in candidates:
        if c:
            p = Path(c.rstrip("\\/"))
            if (p / "lib" / "xboxkrnl.lib").is_file():
                return p
    raise SystemExit("ERROR: RXDK installation not found (set RXDK_LIBS)")


def collect_objects(build_dir: Path, libs: list[str]) -> list[Path]:
    objs: list[Path] = []
    for lib in libs:
        d = build_dir / "CMakeFiles" / f"{lib}.dir"
        if not d.is_dir():
            continue
        for p in sorted(d.rglob("*.obj")):
            if "CMakeCCompilerId" in p.name or "CMakeCXXCompilerId" in p.name:
                continue
            objs.append(p)
    return objs


def run_checked(cmd: list[str], label: str) -> None:
    print(f"[rxdk] {label}: {' '.join(cmd[:6])}{' ...' if len(cmd) > 6 else ''}")
    res = subprocess.run(cmd, text=True, capture_output=True)
    if res.stdout:
        print(res.stdout, end="")
    if res.stderr:
        print(res.stderr, end="", file=sys.stderr)
    if res.returncode != 0:
        raise SystemExit(f"ERROR: {label} failed with exit code {res.returncode}")


def compile_smoke_main(repo: Path, rxdk: Path, out_dir: Path) -> Path:
    src = repo / "port" / "xbox" / "rxdk" / "rx_smoke_main.cpp"
    obj = out_dir / "rx_smoke_main.obj"
    cmd = [
        "clang++",
        "-target", "i386-pc-windows-msvc",
        "-march=pentium3",
        "-std=c++17",
        "-fms-extensions",
        "-fms-compatibility",
        "-fms-compatibility-version=13.10",
        "-fno-exceptions",
        "-fno-rtti",
        "-fno-threadsafe-statics",
        "-fno-sized-deallocation",
        "-D_XBOX", "-DXBOX", "-D_X86_", "-DWIN32_LEAN_AND_MEAN",
        "-D_NTOS_", "-D_MT", "-DNDEBUG", "-DPORT_XBOX=1", "-DHALO3_RXDK=1",
        "-Wno-microsoft-include", "-Wno-pragma-pack", "-Wno-ignored-pragmas",
        "-Wno-deprecated-declarations", "-Wno-writable-strings",
        "-Wno-microsoft-cast", "-Wno-unknown-pragmas", "-Wno-extra-tokens",
        "-Wno-nonportable-include-path", "-Wno-typedef-redefinition",
        "-Wno-comment", "-Wno-ignored-pragma-intrinsic",
        "-Wno-dynamic-exception-spec", "-Wno-missing-prototype-for-cc",
        "-Wno-incompatible-library-redeclaration",
        "-include", str(repo / "port" / "xbox" / "rxdk" / "include" / "rxdk_compat.h"),
        f"-I{repo / 'port' / 'xbox' / 'rxdk'}",
        f"-I{repo / 'port' / 'xbox' / 'rxdk' / 'include'}",
        f"-I{repo / 'port' / 'xbox' / 'src'}",
        f"-I{repo / 'port' / 'xbox' / 'include'}",
        f"-I{rxdk / 'include'}",
        "-O2",
        "-c", str(src),
        "-o", str(obj),
    ]
    run_checked(cmd, "compile rx_smoke_main.cpp")
    return obj


def main() -> int:
    ap = argparse.ArgumentParser(description="Link halo3-xbox with RXDK (lld-link + imagebld.exe)")
    ap.add_argument("--build-dir", default="build-xbox-rxdk", help="CMake build directory")
    ap.add_argument("--rxdk-dir", default=None, help="Path to RXDK xbox directory")
    ap.add_argument("--linker", default=None, help="Explicit path to MSVC link.exe or lld-link")
    ap.add_argument("--smoke", action="store_true", help="Link standalone RXDK smoke-test XBE")
    ap.add_argument("--debug", action="store_true", help="Link against debug RXDK libraries")
    ap.add_argument("--title", default="Halo 3 RXDK Smoke", help="XBE title string")
    ap.add_argument("--title-id", default="4D5307E6", help="Hex XBE Title ID")
    args = ap.parse_args()

    repo = Path(os.path.abspath(__file__)).parents[3]
    build_dir = Path(os.path.abspath(args.build_dir))
    rxdk = find_rxdk(args.rxdk_dir)
    linker, is_lld = find_linker(args.linker)
    imagebld = rxdk / "bin" / "imagebld.exe"
    if not imagebld.is_file():
        raise SystemExit(f"ERROR: imagebld.exe not found at {imagebld}")

    if args.smoke:
        out_dir = build_dir / "smoke"
        out_dir.mkdir(parents=True, exist_ok=True)
        objs = collect_objects(build_dir, ["halo3_xbox", "halo3_bearssl"])
        if not objs:
            raise SystemExit(f"ERROR: no halo3_xbox objects under {build_dir}/CMakeFiles")
        objs.append(compile_smoke_main(repo, rxdk, out_dir))
        exe = out_dir / "halo3_rxdk_smoke.exe"
        map_file = out_dir / "halo3_rxdk_smoke.map"
        xbe = out_dir / "default.xbe"
    else:
        raise SystemExit("Full Halo 3 game link requires Odin stubgen/datagen + retail default.pe; use --smoke for Phase 2 verification.")

    libs = RXDK_LINK_LIBS_DEBUG if args.debug else RXDK_LINK_LIBS_RELEASE
    rsp = out_dir / "objects.rsp"
    rsp.write_text("\n".join(f'"{o}"' for o in objs) + "\n", encoding="utf-8")

    # Note: NO /force:multiple — real duplicate symbols must fail the link.
    link_cmd = [
        linker,
        "/nologo",
        "/subsystem:windows",
        "/fixed:no",
        "/base:0x00010000",
        "/machine:x86",
        "/entry:mainCRTStartup",
        "/nodefaultlib",
        "/safeseh:no",
        "/stack:0x80000",
        "/opt:ref",
        "/opt:noicf",
        "/incremental:no",
        "/ignore:4078",
        "/ignore:4254",
        f"/libpath:{rxdk / 'lib'}",
        f"/map:{map_file}",
        f"/out:{exe}",
        *KERNEL_ALTERNATES,
        f"@{rsp}",
        *libs,
    ]
    if is_lld:
        link_cmd.insert(1, "/merge:.edata=.edataxb")
        link_cmd.insert(1, "/errorlimit:0")
    run_checked(link_cmd, f"{Path(linker).name} ({len(objs)} objects)")

    sse_check = repo / "port" / "xbox" / "tools" / "xbe_sse_alignment_check.py"
    if sse_check.is_file():
        run_checked(
            [sys.executable, str(sse_check), "--objdump", "llvm-objdump", str(exe), str(map_file)],
            "SSE alignment check",
        )

    patchsub = rxdk / "bin" / "patchsubsystem.exe"
    if not is_lld and patchsub.is_file():
        run_checked([str(patchsub), "-i", str(exe), "-s", "0x000E"], "patchsubsystem.exe")

    imagebld_cmd = [
        str(imagebld),
        f"/IN:{exe}",
        f"/OUT:{xbe}",
        f"/MAP:{map_file}",
        f"/TESTNAME:{args.title}",
        f"/TESTID:0x{args.title_id}",
        "/NOLIBWARN",
        "/STACK:0x80000",
        "/INITFLAGS:0x00000001",
    ]
    run_checked(imagebld_cmd, "imagebld.exe")

    xbe_flags = repo / "port" / "xbox" / "tools" / "xbe_flags.py"
    if xbe_flags.is_file():
        run_checked([sys.executable, str(xbe_flags), str(xbe), args.title_id], "xbe_flags.py")

    print(f"[rxdk] SUCCESS: {xbe} ({xbe.stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
