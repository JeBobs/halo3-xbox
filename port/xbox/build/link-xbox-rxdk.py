#!/usr/bin/env python3
"""
Native Windows RXDK linker for halo3-xbox.

Supports two modes:
  1. --smoke: links standalone RXDK smoke-test XBE (halo3_xbox + rx_smoke_main.cpp).
  2. --retail <default.pe>: full Halo 3 game link:
       Step 0: Collect CMake objects (excluding sdk-replaced-units.txt).
       Step 1: Recompile TU & header overrides (port/xbox/override ahead of port/probe).
       Step 2: Compile probe extras (port/probe/extra, overridden by port/xbox/override/extra).
       Step 3: Trial link -> stubgen.exe -> datagen.exe survey -> stubs.obj.
       Step 4: Final link (MSVC link.exe + RXDK libs, xonline.lib NEVER xonlineS.lib)
               -> SSE alignment check -> imagebld.exe -> xbe_flags.py.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import glob
import hashlib
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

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

SKIPPED_EXTRAS = {
    "guide_ingame_ui.cpp",
    "ui_mouse.cpp",
}


def for_linker(path: Path) -> str:
    """A file as the linker and imagebld take it: relative where a path starts with their options' own '/' (Linux)."""
    return str(path) if os.name == "nt" else os.path.relpath(path)


def windows_program(path: Path) -> list[str]:
    """The kit's own programs: as they are on Windows, with Wine elsewhere."""
    if os.name == "nt":
        return [str(path)]
    wine = shutil.which("wine")
    if not wine:
        raise SystemExit(f"ERROR: {path.name} needs Wine here")
    return [wine, str(path)]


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


def find_odin() -> str:
    found = shutil.which("odin")
    if found:
        return found
    local_app = os.environ.get("LOCALAPPDATA", "")
    if local_app:
        hits = glob.glob(os.path.join(local_app, "Microsoft", "WinGet", "Packages", "**", "odin.exe"), recursive=True)
        if hits:
            return hits[0]
    raise SystemExit("ERROR: odin.exe not found on PATH or WinGet packages")


def collect_objects(build_dir: Path, libs: list[str], replaced_units: set[str] | None = None) -> list[Path]:
    objs: list[Path] = []
    seen: set[str] = set()
    game_dir_marker = "CMakeFiles/halo3_game.dir/"
    for lib in libs:
        d = build_dir / "CMakeFiles" / f"{lib}.dir"
        if not d.is_dir():
            continue
        for p in sorted(d.rglob("*.obj")):
            if "CMakeCCompilerId" in p.name or "CMakeCXXCompilerId" in p.name:
                continue
            posix = p.as_posix()
            if replaced_units and game_dir_marker in posix:
                stem = posix[:-4] if posix.endswith(".obj") else posix
                if any(stem.endswith("/" + u) for u in replaced_units):
                    continue
            key = os.path.normcase(str(p))
            if key in seen:
                continue
            seen.add(key)
            objs.append(p)
    return objs


def run_checked(cmd: list[str], label: str, cwd: Path | None = None) -> None:
    print(f"[rxdk] {label}: {' '.join(cmd[:6])}{' ...' if len(cmd) > 6 else ''}")
    res = subprocess.run(cmd, text=True, capture_output=True, cwd=str(cwd) if cwd else None)
    if res.stdout:
        print(res.stdout, end="")
    if res.stderr:
        print(res.stderr, end="", file=sys.stderr)
    if res.returncode != 0:
        raise SystemExit(f"ERROR: {label} failed with exit code {res.returncode}")


def run_batched_to_file(tool: str, base_args: list[str], objs: list[Path], out_path: Path, batch_size: int = 80) -> None:
    with out_path.open("w", encoding="utf-8", errors="replace") as out:
        for i in range(0, len(objs), batch_size):
            batch = [str(p) for p in objs[i : i + batch_size]]
            res = subprocess.run([tool, *base_args, *batch], stdout=out, stderr=subprocess.DEVNULL, text=True)
            if res.returncode != 0 and tool.endswith("objdump"):
                raise SystemExit(f"ERROR: {tool} failed on batch {i // batch_size}")


def load_replaced_units(repo: Path) -> set[str]:
    p = repo / "port" / "build" / "sdk-replaced-units.txt"
    if not p.is_file():
        return set()
    units: set[str] = set()
    for line in p.read_text(encoding="utf-8").splitlines():
        s = line.strip()
        if s and not s.startswith("#"):
            # Strip trailing .cpp if present (Ninja obj paths keep .cpp.obj, wait: match suffix)
            units.add(s)
    return units


def parse_ninja_blocks(ninja_file: Path) -> dict[str, dict[str, str]]:
    """Map build output key -> dict of DEFINES, FLAGS, INCLUDES (for halo3_game objects)."""
    blocks: dict[str, dict[str, str]] = {}
    cur_key: str | None = None
    with ninja_file.open("r", encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = raw.rstrip("\r\n")
            if line.startswith("build "):
                # e.g. build CMakeFiles/halo3_game.dir/...cpp.obj: CXX_COMPILER...
                colon = line.find(":")
                if colon > 6:
                    key = line[6:colon].strip()
                    if key.startswith("CMakeFiles/halo3_game.dir/") and key.endswith(".obj"):
                        cur_key = key
                        blocks[cur_key] = {}
                        continue
                cur_key = None
            elif cur_key is not None and line.startswith("  "):
                m = re.match(r"^  (DEFINES|FLAGS|INCLUDES) = (.*)$", line)
                if m:
                    blocks[cur_key][m.group(1)] = m.group(2)
    return blocks


def split_win_cmd(text: str) -> list[str]:
    """Split a CMake-generated Ninja flag string respecting mid-token quotes and escapes."""
    tokens: list[str] = []
    cur: list[str] = []
    in_quotes = False
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == "\\" and i + 1 < n and text[i + 1] == '"':
            cur.append('"')
            i += 2
            continue
        if ch == '"':
            in_quotes = not in_quotes
            i += 1
            continue
        if ch.isspace() and not in_quotes:
            if cur:
                tokens.append("".join(cur))
                cur = []
            i += 1
            continue
        cur.append(ch)
        i += 1
    if cur:
        tokens.append("".join(cur))
    return tokens


def parse_msvc_undefined(log_text: str) -> list[str]:
    """Extract raw COFF symbol names from MSVC link.exe LNK2001/LNK2019 lines."""
    syms: set[str] = set()
    # C++: unresolved external symbol "demangled" (?mangled@@...) referenced in ...
    # C:   unresolved external symbol _c_name referenced in ...
    for line in log_text.splitlines():
        if "LNK2001:" not in line and "LNK2019:" not in line:
            continue
        m_cpp = re.search(r'unresolved external symbol ".*?" \(([^)\s]+)\)', line)
        if m_cpp:
            syms.add(m_cpp.group(1))
            continue
        m_c = re.search(r'unresolved external symbol (\S+)', line)
        if m_c:
            syms.add(m_c.group(1).strip('"'))
    return sorted(syms)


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


def ensure_odin_tools(repo: Path, build_dir: Path) -> tuple[Path, Path]:
    tools_dir = build_dir / "tools"
    tools_dir.mkdir(parents=True, exist_ok=True)
    stubgen = tools_dir / "stubgen.exe"
    datagen = tools_dir / "datagen.exe"
    odin: str | None = None
    for name, out_exe in (("stubgen", stubgen), ("datagen", datagen)):
        src = repo / "port" / "tools" / name / "main.odin"
        if not out_exe.is_file() or src.stat().st_mtime > out_exe.stat().st_mtime:
            if odin is None:
                odin = find_odin()
            run_checked([odin, "build", str(repo / "port" / "tools" / name), f"-out:{out_exe}", "-o:speed"], f"odin build {name}")
    return stubgen, datagen


def find_block_for_rel(blocks: dict[str, dict[str, str]], rel_posix: str) -> tuple[str, dict[str, str]] | None:
    suffix = "/tu/" + rel_posix + ".obj"
    for key, val in blocks.items():
        if key.replace("\\", "/").lower().endswith(suffix.lower()):
            return key, val
    return None


def compile_override_and_extras(
    repo: Path,
    build_dir: Path,
    here: Path,
    out: Path,
    blocks: dict[str, dict[str, str]],
    jobs: int,
) -> tuple[dict[str, Path], list[Path]]:
    src = repo / "port" / "probe"
    xsrc = repo / "port" / "xbox" / "override"
    (xsrc / "tu").mkdir(parents=True, exist_ok=True)
    (xsrc / "include").mkdir(parents=True, exist_ok=True)

    # Collect header overrides
    headers: dict[str, Path] = {}
    for layer in (src / "include", xsrc / "include"):
        if layer.is_dir():
            for h in sorted(layer.rglob("*.h")):
                rel = h.relative_to(layer).as_posix()
                headers[rel] = h
    header_list = sorted(headers.keys())
    overlay_path = out / "header-overlay.yaml"
    roots = []
    repo_inc = (repo / "include").as_posix()
    for rel in header_list:
        roots.append(
            f"  {{ 'type': 'file', 'name': '{repo_inc}/{rel}', 'external-contents': '{headers[rel].as_posix()}' }}"
        )
    overlay_path.write_text(
        "{ 'version': 0, 'case-sensitive': 'false', 'roots': [\n" + ",\n".join(roots) + "\n] }\n",
        encoding="utf-8",
    )
    headers_hash_src = "\n".join(f"{r}:{headers[r].as_posix()}" for r in header_list).encode("utf-8")
    headers_sum = hashlib.md5(headers_hash_src).hexdigest()[:12]

    # Query ninja -t deps to find halo3_game units depending on overridden headers
    header_units: set[str] = set()
    if header_list:
        header_low = {os.path.normcase(f"{repo_inc}/{r}") for r in header_list}
        deps_res = subprocess.run(["ninja", "-C", str(build_dir), "-t", "deps"], capture_output=True, text=True)
        cur_obj: str | None = None
        for line in deps_res.stdout.splitlines():
            if not line.startswith(" "):
                m = re.match(r"^([^ ]+):\s+#deps", line)
                cur_obj = m.group(1) if m else None
                continue
            if cur_obj and cur_obj.startswith("CMakeFiles/halo3_game.dir/"):
                dep = os.path.normcase(line.strip().replace("\\", "/"))
                if dep in header_low or any(dep.endswith("/include/" + r.lower()) for r in header_list):
                    idx = cur_obj.lower().find("/tu/")
                    if idx >= 0 and cur_obj.endswith(".obj"):
                        header_units.add(cur_obj[idx + 4 : -4])

    # Collect TU overrides + header-affected units
    units: set[str] = set(header_units)
    for layer in (src / "tu", xsrc / "tu"):
        if layer.is_dir():
            for u in sorted(layer.rglob("*.cpp")):
                units.add(u.relative_to(layer).as_posix())
    sorted_units = sorted(units)

    inc_override_flags: list[str] = []
    if (xsrc / "include").is_dir():
        inc_override_flags += [f"-I{xsrc / 'include'}"]
    if (src / "include").is_dir():
        inc_override_flags += [f"-I{src / 'include'}"]

    # Determine newest header mtime across include dirs for simple freshness check
    def newest_mtime(dirs: list[Path]) -> float:
        mt = 0.0
        for d in dirs:
            if d.is_dir():
                for p in d.rglob("*.h"):
                    try:
                        m = p.stat().st_mtime
                        if m > mt:
                            mt = m
                    except OSError:
                        pass
        return mt

    hdr_mtime = newest_mtime([
        repo / "include",
        src / "include",
        xsrc / "include",
        repo / "port" / "sdk" / "include",
        repo / "port" / "sdk" / "xbox-api" / "include",
    ])

    subst: dict[str, Path] = {}
    compile_jobs: list[tuple[str, Path, list[str], str, Path]] = []
    for rel in sorted_units:
        found = find_block_for_rel(blocks, rel)
        if not found:
            raise SystemExit(f"ERROR: no build.ninja block for override unit {rel}")
        obj_key, blk = found
        orig = repo / "tu" / rel
        unit = orig
        if (src / "tu" / rel).is_file():
            unit = src / "tu" / rel
        if (xsrc / "tu" / rel).is_file():
            unit = xsrc / "tu" / rel
        obj = here / "obj" / (rel + ".obj")
        obj.parent.mkdir(parents=True, exist_ok=True)
        recipe_path = Path(str(obj) + ".recipe")

        use_overlay = rel in header_units
        defines = split_win_cmd(blk.get("DEFINES", ""))
        includes = split_win_cmd(blk.get("INCLUDES", ""))
        flags = split_win_cmd(blk.get("FLAGS", ""))
        recipe = f"{unit}|overlay={use_overlay}|flags={' '.join(flags)}|hdr={headers_sum}"

        old_recipe = recipe_path.read_text(encoding="utf-8") if recipe_path.is_file() else ""
        up_to_date = (
            obj.is_file()
            and old_recipe == recipe
            and obj.stat().st_mtime >= unit.stat().st_mtime
            and obj.stat().st_mtime >= hdr_mtime
        )
        orig_full = os.path.normcase(str(build_dir / obj_key))
        subst[orig_full] = obj
        if up_to_date:
            continue

        cmd = [
            "clang++",
            "--target=i386-pc-windows-msvc",
            *defines,
            "-iquote", str(orig.parent),
            *inc_override_flags,
        ]
        if use_overlay:
            cmd += ["-ivfsoverlay", str(overlay_path)]
        cmd += [*includes, *flags, "-c", str(unit), "-o", str(obj)]
        compile_jobs.append((rel, recipe_path, cmd, recipe, obj))

    print(f"[rxdk] overrides: {len(sorted_units)} total ({len(header_units)} via header overlay, {len(compile_jobs)} to compile)")
    if compile_jobs:
        failures: list[str] = []

        def run_one(job: tuple[str, Path, list[str], str, Path]) -> tuple[str, int, str]:
            rel, rpath, cmd, recipe, _ = job
            r = subprocess.run(cmd, capture_output=True, text=True)
            if r.returncode == 0:
                rpath.write_text(recipe, encoding="utf-8")
                return rel, 0, ""
            return rel, r.returncode, (r.stderr or r.stdout)[-1000:]

        with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
            futs = [pool.submit(run_one, j) for j in compile_jobs]
            for fut in as_completed(futs):
                rel, rc, err = fut.result()
                if rc != 0:
                    failures.append(f"{rel}: {err}")
        if failures:
            print(f"[rxdk] {len(failures)} override compile failures:", file=sys.stderr)
            for f in failures[:15]:
                print(f, file=sys.stderr)
            raise SystemExit(1)

    # Step 2: probe extras
    ps = find_block_for_rel(blocks, "blamlibxbox/particle_system.cpp")
    if not ps:
        raise SystemExit("ERROR: missing build.ninja block for blamlibxbox/particle_system.cpp")
    _, ps_blk = ps
    ps_defines = split_win_cmd(ps_blk.get("DEFINES", ""))
    ps_includes = split_win_cmd(ps_blk.get("INCLUDES", ""))
    ps_flags = split_win_cmd(ps_blk.get("FLAGS", ""))
    port_abi = repo / "port" / "sdk" / "runtime" / "port_abi.h"

    extra_objs: list[Path] = []
    extra_dir = src / "extra"
    if extra_dir.is_dir():
        for unit in sorted(extra_dir.glob("*.cpp")):
            if unit.name in SKIPPED_EXTRAS:
                continue
            ov = xsrc / "extra" / unit.name
            if ov.is_file():
                unit = ov
            obj = here / "obj" / f"extra_{unit.name}.obj"
            recipe_path = Path(str(obj) + ".recipe")
            recipe = f"{unit}|flags={' '.join(ps_flags)}"
            old_recipe = recipe_path.read_text(encoding="utf-8") if recipe_path.is_file() else ""
            if (not obj.is_file() or old_recipe != recipe or obj.stat().st_mtime < unit.stat().st_mtime
                    or obj.stat().st_mtime < port_abi.stat().st_mtime):
                cmd = [
                    "clang++",
                    "--target=i386-pc-windows-msvc",
                    *ps_defines,
                    "-DHALO3_RELEASE_BUILD=1",
                    "-DPORT_XBOX=1",
                    *inc_override_flags,
                    *ps_includes,
                    *ps_flags,
                    "-include", str(port_abi),
                    "-iquote", str(repo / "port" / "sdk"),
                    "-c", str(unit),
                    "-o", str(obj),
                ]
                run_checked(cmd, f"compile extra {unit.name}")
                recipe_path.write_text(recipe, encoding="utf-8")
            extra_objs.append(obj)

    return subst, extra_objs


def finalize_xbe(
    repo: Path,
    rxdk: Path,
    exe: Path,
    map_file: Path,
    xbe: Path,
    title: str,
    title_id: str,
) -> None:
    sse_check = repo / "port" / "xbox" / "tools" / "xbe_sse_alignment_check.py"
    if sse_check.is_file():
        run_checked(
            [sys.executable, str(sse_check), "--objdump", "llvm-objdump", str(exe), str(map_file)],
            "SSE alignment check",
        )

    # (imagebld takes no other subsystem than the Xbox's, 14, which neither linker knows)
    with exe.open("r+b") as f:
        f.seek(0x3C)
        f.seek(int.from_bytes(f.read(4), "little") + 24 + 68)
        f.write((14).to_bytes(2, "little"))

    title_image = xbe.with_name("title_image.xpr")
    run_checked(
        [*windows_program(rxdk / "bin" / "bundler.exe"), for_linker(repo / "port" / "xbox" / "build" / "title_image.rdf"),
         "-o", for_linker(title_image), "-h", for_linker(title_image.with_suffix(".h"))],
        "bundler.exe",
    )

    imagebld = rxdk / "bin" / "imagebld.exe"
    imagebld_cmd = [
        *windows_program(imagebld),
        f"/IN:{for_linker(exe)}",
        f"/OUT:{for_linker(xbe)}",
        f"/MAP:{for_linker(map_file)}",
        f"/TESTNAME:{title}",
        f"/TESTID:0x{title_id}",
        f"/TITLEIMAGE:{for_linker(title_image)}",
        "/NOLIBWARN",
        "/NOPRELOAD:BINK",
        "/NOPRELOAD:D3DX",
        "/STACK:0x80000",
        "/INITFLAGS:0x00000001",
    ]
    run_checked(imagebld_cmd, "imagebld.exe")

    xbe_flags = repo / "port" / "xbox" / "tools" / "xbe_flags.py"
    if xbe_flags.is_file():
        run_checked([sys.executable, str(xbe_flags), str(xbe), title_id], "xbe_flags.py")

    print(f"[rxdk] SUCCESS: {xbe} ({xbe.stat().st_size:,} bytes)")


def deploy_xbe(xbe: Path, map_file: Path, deploy_dir: Path) -> None:
    deploy_dir.mkdir(parents=True, exist_ok=True)
    dst_xbe = deploy_dir / "default.xbe"
    backup = deploy_dir / "default.xbe.nxdk.bak"
    if dst_xbe.is_file() and not backup.is_file():
        shutil.copy2(dst_xbe, backup)
        print(f"[rxdk] backed up previous default.xbe -> {backup}")
    shutil.copy2(xbe, dst_xbe)
    print(f"[rxdk] deployed {dst_xbe} ({dst_xbe.stat().st_size:,} bytes)")
    if map_file.is_file():
        dst_map = deploy_dir / "halo3.map"
        shutil.copy2(map_file, dst_map)
        print(f"[rxdk] deployed {dst_map} ({dst_map.stat().st_size:,} bytes)")


def main() -> int:
    ap = argparse.ArgumentParser(description="Link halo3-xbox with RXDK (MSVC link.exe + imagebld.exe)")
    ap.add_argument("--build-dir", default="build-xbox-rxdk", help="CMake build directory")
    ap.add_argument("--rxdk-dir", default=None, help="Path to RXDK xbox directory")
    ap.add_argument("--linker", default=None, help="Explicit path to MSVC link.exe or lld-link")
    ap.add_argument("--smoke", action="store_true", help="Link standalone RXDK smoke-test XBE")
    ap.add_argument("--retail", default=None, help="Path to mapped retail default.pe for full Halo 3 link")
    ap.add_argument("--debug", action="store_true", help="Link against debug RXDK libraries")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="Parallel override compile jobs")
    ap.add_argument("--title", default=None, help="XBE title string")
    ap.add_argument("--title-id", default="4D5307E6", help="Hex XBE Title ID")
    ap.add_argument("--deploy", default=None, help="Copy default.xbe and halo3.map into this FTP/game folder")
    args = ap.parse_args()

    repo = Path(os.path.abspath(__file__)).parents[3]
    build_dir = Path(os.path.abspath(args.build_dir))
    rxdk = find_rxdk(args.rxdk_dir)
    linker, is_lld = find_linker(args.linker)
    imagebld = rxdk / "bin" / "imagebld.exe"
    if not imagebld.is_file():
        raise SystemExit(f"ERROR: imagebld.exe not found at {imagebld}")

    libs = RXDK_LINK_LIBS_DEBUG if args.debug else RXDK_LINK_LIBS_RELEASE

    if args.smoke:
        out_dir = build_dir / "smoke"
        out_dir.mkdir(parents=True, exist_ok=True)
        objs = [
            o for o in collect_objects(build_dir, ["halo3_xbox", "halo3_bearssl"])
            if o.name != "rx_gpu_err_hook.cpp.obj"
        ]
        if not objs:
            raise SystemExit(f"ERROR: no halo3_xbox objects under {build_dir}/CMakeFiles")
        objs.append(compile_smoke_main(repo, rxdk, out_dir))
        exe = out_dir / "halo3_rxdk_smoke.exe"
        map_file = out_dir / "halo3_rxdk_smoke.map"
        xbe = out_dir / "default.xbe"
        rsp = out_dir / "objects.rsp"
        rsp.write_text("\n".join(f'"{for_linker(o)}"' for o in objs) + "\n", encoding="utf-8")

        link_cmd = [
            linker, "/nologo", "/subsystem:windows", "/fixed:no", "/base:0x00010000",
            "/machine:x86", "/entry:mainCRTStartup", "/nodefaultlib", "/safeseh:no",
            "/stack:0x80000", "/opt:ref", "/opt:noicf", "/incremental:no",
            "/ignore:4078", "/ignore:4254",
            f"/libpath:{rxdk / 'lib'}", f"/map:{map_file}", f"/out:{exe}",
            *KERNEL_ALTERNATES, f"@{rsp}", *libs,
        ]
        if is_lld:
            link_cmd.insert(1, "/merge:.edata=.edataxb")
            link_cmd.insert(1, "/errorlimit:0")
        run_checked(link_cmd, f"{Path(linker).name} ({len(objs)} objects)")
        finalize_xbe(repo, rxdk, exe, map_file, xbe, args.title or "Halo 3 RXDK Smoke", args.title_id)
        if args.deploy:
            deploy_xbe(xbe, map_file, Path(args.deploy))
        return 0

    if not args.retail:
        raise SystemExit("Specify either --smoke or --retail <path/to/default.pe>")
    retail = Path(os.path.abspath(args.retail))
    if not retail.is_file():
        raise SystemExit(f"ERROR: retail image not found at {retail}")

    here = build_dir / "xbe"
    out = here / "link"
    out.mkdir(parents=True, exist_ok=True)
    (here / "obj").mkdir(parents=True, exist_ok=True)

    stubgen, datagen = ensure_odin_tools(repo, build_dir)
    replaced = load_replaced_units(repo)
    base_objs = collect_objects(
        build_dir,
        ["halo3_game", "halo3_runtime", "halo3_sdk", "halo3_data", "halo3_xbox", "halo3_bearssl"],
        replaced_units=replaced,
    )
    print(f"[rxdk] {len(base_objs)} objects from CMake (replaced excluded: {len(replaced)})")

    blocks = parse_ninja_blocks(build_dir / "build.ninja")
    subst, extra_objs = compile_override_and_extras(repo, build_dir, here, out, blocks, args.jobs)

    all_objs: list[Path] = list(extra_objs)
    for o in base_objs:
        key = os.path.normcase(str(o))
        all_objs.append(subst.get(key, o))
    rsp = out / "objects.rsp"
    rsp.write_text("\n".join(f'"{for_linker(o)}"' for o in all_objs) + "\n", encoding="utf-8")

    order_file = repo / "port" / "xbox" / "build" / "function-order.txt"
    run_checked([sys.executable, str(repo / "port" / "xbox" / "tools" / "order_sections.py"), str(rsp), str(order_file)],
        "order_sections.py")

    base_link = [
        linker, "/nologo", "/subsystem:windows", "/fixed:no", "/base:0x00010000",
        "/machine:x86", "/entry:mainCRTStartup", "/nodefaultlib", "/safeseh:no",
        "/stack:0x80000", "/opt:ref", "/opt:noicf", "/incremental:no",
        "/ignore:4078", "/ignore:4254",
        f"/libpath:{rxdk / 'lib'}",
        *KERNEL_ALTERNATES,
    ]
    if not is_lld:      # (no list of the sections for debuggers among the constants)
        base_link.append("/nocoffgrpinfo")
    if is_lld:
        base_link.insert(1, "/merge:.edata=.edataxb")
        base_link.insert(1, "/errorlimit:0")
        base_link.insert(1, "/demangle:no")     # (the names of undefined symbols as undefined-known.txt has them)
        # (LLD 21 crashes where dsound.lib or d3d8.lib merges three sections into its own, the uninitialised one among them;
        # the command line's order goes before the library's)
        base_link[1:1] = ["/merge:DSOUND_URW=.data", "/merge:D3D_URW=.data"]

    # Trial link to discover undefined symbols
    trial_exe = out / "trial.exe"
    trial_log = out / "trial.log"
    trial_cmd = [*base_link, "/force:unresolved", "/force:multiple", f"/out:{trial_exe}", f"@{rsp}", *libs]
    trial_exe.unlink(missing_ok=True)
    print(f"[rxdk] trial link ({len(all_objs)} objects)...")
    trial_res = subprocess.run(trial_cmd, text=True, capture_output=True)
    trial_text = (trial_res.stdout or "") + "\n" + (trial_res.stderr or "")
    trial_log.write_text(trial_text, encoding="utf-8")
    if trial_res.returncode not in (0, 1) and not trial_exe.is_file():      # (a crash: the list of undefined symbols may be cut short)
        raise SystemExit(f"ERROR: the trial link ended with {trial_res.returncode:#x}: {trial_log}")

    undefined = parse_msvc_undefined(trial_text)
    if is_lld:
        for m in re.finditer(r"undefined symbol: (\S+)", trial_text):
            undefined.append(m.group(1))
        undefined = sorted(set(undefined))
    undef_file = out / "undefined.txt"
    undef_file.write_text("\n".join(undefined) + ("\n" if undefined else ""), encoding="utf-8")
    print(f"[rxdk] {len(undefined)} undefined symbols")
    # The functions nobody has are known, and nothing calls them; a new one is a call into nothing at run time (an inline
    # function defined in one unit only, which a build with a profile no longer emits there): the build stops
    known = (repo / "port" / "xbox" / "build" / "undefined-known.txt").read_text(encoding="utf-8").split()
    unknown = sorted(set(undefined) - set(known))
    if unknown:
        raise SystemExit("ERROR: unresolved, defined nowhere (known ones: port/xbox/build/undefined-known.txt):\n  " + "\n  ".join(unknown))

    relocs_file = out / "relocs.txt"
    defined_file = out / "defined.txt"
    print("[rxdk] collecting relocations and defined symbols...")
    run_batched_to_file("llvm-objdump", ["-r"], all_objs, relocs_file, batch_size=60)
    raw_defined = out / "defined-raw.txt"
    run_batched_to_file("llvm-nm", ["--defined-only", "--extern-only", "--format=just-symbols"], all_objs, raw_defined, batch_size=80)
    defined_sorted = sorted(set(raw_defined.read_text(encoding="utf-8", errors="replace").splitlines()))
    defined_file.write_text("\n".join(s for s in defined_sorted if s) + "\n", encoding="utf-8")

    owners = repo / "metadata" / "matching" / "data-owners.tsv"
    aliases = out / "aliases.ld"
    stubs_tsv = out / "stubs.tsv"
    data_stubs = out / "data-stubs.txt"
    retail_data = out / "retail-data.tsv"
    stubs_s = out / "stubs.s"
    stubs_obj = out / "stubs.obj"

    run_checked([str(stubgen), "coff", str(undef_file), str(relocs_file), str(owners), str(defined_file), str(aliases), str(stubs_tsv)], "stubgen (list)")
    data_rows = []
    for line in stubs_tsv.read_text(encoding="utf-8").splitlines():
        parts = line.split("\t")
        if len(parts) >= 2 and parts[0] == "data":
            data_rows.append(parts[1])
    data_stubs.write_text("\n".join(data_rows) + ("\n" if data_rows else ""), encoding="utf-8")

    rd = subprocess.run([str(datagen), "survey", str(data_stubs), str(retail), str(repo)], capture_output=True, text=True)
    retail_data.write_text(rd.stdout, encoding="utf-8")
    (out / "retail-data.log").write_text(rd.stderr, encoding="utf-8")
    if rd.returncode != 0:
        print(rd.stderr, file=sys.stderr)
        raise SystemExit(f"ERROR: datagen survey failed with exit code {rd.returncode}")

    st = subprocess.run(
        [str(stubgen), "coff", str(undef_file), str(relocs_file), str(owners), str(defined_file), str(aliases), str(stubs_tsv), str(retail_data)],
        capture_output=True, text=True,
    )
    stubs_s.write_text(st.stdout, encoding="utf-8")
    (out / "stubgen.log").write_text(st.stderr, encoding="utf-8")
    if st.stderr:
        print(st.stderr, end="")
    if st.returncode != 0:
        raise SystemExit(f"ERROR: stubgen failed with exit code {st.returncode}")

    run_checked(["clang", "--target=i386-pc-windows-msvc", "-c", str(stubs_s), "-o", str(stubs_obj)], "assemble stubs.s")

    exe = here / "halo3.exe"
    map_file = out / "halo3.map"
    xbe = here / "default.xbe"
    final_cmd = [*base_link]
    if args.retail:     # (the units under override/ replace the game's own: the first definition is the one)
        final_cmd.append("/force:multiple")
    final_cmd += [f"/map:{map_file}", f"/out:{exe}", f"@{rsp}", for_linker(stubs_obj), *libs]
    run_checked(final_cmd, f"final {Path(linker).name} ({len(all_objs) + 1} objects)")
    run_checked([sys.executable, str(repo / "port" / "xbox" / "tools" / "lent_range.py"), str(exe), str(map_file), str(rsp), str(order_file)],
        "lent_range.py")
    finalize_xbe(repo, rxdk, exe, map_file, xbe, args.title or "Halo 3", args.title_id)
    if args.deploy:
        deploy_xbe(xbe, map_file, Path(args.deploy))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
