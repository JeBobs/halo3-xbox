"""Builds the updater, a program of its own: build-xbox-rxdk/updater/default.xbe, and beside it update.txt, which it reads.

  python build.py [server=http://host:port] [key=...] [token=...] [auto=...]   (what is not given stays as update.txt has it)
  python build.py --pc     the engine's check program for this PC (../service/check.py uses it)

Put the two files in a folder of their own on the console (E:\\Apps\\Halo 3 Updater) and start it."""
import importlib.util, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
S = Path(__file__).absolute().parent; R = S.parents[3]; H = R / "build-xbox-rxdk/updater"; B = R / "port/xbox/third_party/bearssl"
pc = "--pc" in sys.argv; O = H / ("pc" if pc else "obj"); O.mkdir(parents=True, exist_ok=True)
sp = importlib.util.spec_from_file_location("lx", R / "port/xbox/build/link-xbox-rxdk.py"); lx = importlib.util.module_from_spec(sp); sp.loader.exec_module(lx)
flags = ["-target", "x86_64-pc-windows-msvc", "-O2", "-D_CRT_SECURE_NO_WARNINGS"]
if not pc:
    # the compiler's settings are the game's (link-xbox-rxdk.py knows them): asked of it, not repeated here
    rx = lx.find_rxdk(None); seen = []
    real, lx.run_checked = lx.run_checked, lambda cmd, label, cwd=None: seen.append(cmd)
    lx.compile_smoke_main(R, rx, H); lx.run_checked = real
    flags = seen[0][1:seen[0].index("-c")] + [f"-I{S / 'launcher'}", "-ffunction-sections", "-fdata-sections"]
plain = [f for f in flags if not f.startswith("-std=") and f not in ("-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-fno-sized-deallocation")]
off = "AES_X86NI SSE2 RDRAND POWER8 INT128 UMUL128 64 USE_URANDOM USE_GETENTROPY USE_UNIX_TIME USE_WIN32_RAND USE_WIN32_TIME GCC CLANG MSC".split()
mine = [S / "update.cpp", S / "update_test.cpp"] if pc else [S / "main.cpp", S / "update.cpp", *sorted((S / "launcher").glob("*.cpp"))]
jobs = [(p, ["clang++", *flags, "-std=c++17", "-Wall", "-Wno-dangling-else", "-Wno-logical-op-parentheses", "-Wno-parentheses", "-Wno-unused-value", "-Wno-comment", f"-I{B / 'inc'}"]) for p in mine]
jobs += [(p, ["clang", *plain, "-w", *(f"-DBR_{n}=0" for n in off), f"-I{B / 'inc'}", f"-I{B / 'src'}"]) for d in ("ec", "hash", "int", "codec", "rand", "mac") for p in sorted((B / "src" / d).glob("*.c"))]
def compile_(job):
    source, cmd = job; obj = O / (source.stem + ".obj")
    third = B in source.parents
    if third and obj.exists(): return obj
    p = subprocess.run([*cmd, "-c", str(source), "-o", str(obj)], capture_output=True, text=True)
    if p.stderr.strip() and not third: print(p.stderr.strip()[:6000])
    if p.returncode: sys.exit(f"{source.name} did not compile\n" + (p.stderr[:3000] if third else ""))
    return obj
with ThreadPoolExecutor(16) as pool: objs = [str(o) for o in pool.map(compile_, jobs)]
if pc:
    subprocess.run(["clang", *flags[:2], *objs, "-lws2_32", "-o", str(O / "update_test.exe")], check=True); sys.exit(print(O / "update_test.exe"))
link, _ = lx.find_linker(None); exe, xbe = H / "updater.exe", H / "default.xbe"
lx.run_checked([link, "/nologo", "/machine:x86", "/subsystem:windows", "/fixed:no", "/base:0x00010000", "/stack:0x20000", "/opt:noicf", "/incremental:no", "/opt:ref", "/nodefaultlib",
    "/entry:mainCRTStartup", f"/libpath:{rx / 'lib'}", f"/map:{H / 'updater.map'}", f"/out:{exe}", "/safeseh:no", "/ignore:4210,4254,4078,4099", *lx.KERNEL_ALTERNATES,
    *objs, "libcmt.lib", "oldnames.lib", "xapilib.lib", "d3d8.lib", "d3dx8.lib", "xgraphics.lib", "xonline.lib", "xboxkrnl.lib"], "link")
lx.run_checked([str(rx / "bin/patchsubsystem.exe"), "-i", str(exe), "-s", "0x000E"], "subsystem")
# (a title of its own: the game's saves and T: are not the updater's)
lx.run_checked([str(rx / "bin/imagebld.exe"), f"/IN:{exe}", f"/OUT:{xbe}", "/TESTNAME:Halo 3 Updater", "/TESTID:0x4D5307F6", "/NOLIBWARN", "/STACK:0x20000", "/INITFLAGS:0x00000000"], "image")
file = H / "update.txt"; have = dict(l.split("=", 1) for l in file.read_text().split() if "=" in l) if file.exists() else {}
have.update(a.split("=", 1) for a in sys.argv[1:] if "=" in a)
file.write_text("".join(f"{k}={v}\r\n" for k, v in have.items() if v), newline="")
print(xbe, xbe.stat().st_size >> 10, "KB;", "update.txt:", ", ".join(k for k, v in have.items() if v) or "EMPTY: server= and key= are missing")
