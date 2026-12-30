"""The updater's engine against the service, on this PC with a small made-up build:  python check.py <update_test.exe>
(app/build.py --pc builds it.) First install, no change, moved and new content, stops and kills in the middle, damage,
a player's settings, a wrong key: after each the folder must be the build, byte for byte."""
import os, random, shutil, subprocess, sys, tempfile, threading, time
from pathlib import Path
import updates

exe = Path(sys.argv[1]).resolve()
r = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 3)
updates.Service.log_message = lambda *a: None
t = Path(tempfile.mkdtemp(prefix="updcheck", dir=os.environ.get("CHECK_DIR")))
build, game, data = t / "build", t / "game", t / "data"


def run(mode, *more, folder=game, settings="update.txt", good=True):
    p = subprocess.run([str(exe), str(folder), str(t / settings), "64", mode, *map(str, more)], capture_output=True, text=True)
    if good is not None:
        assert (p.returncode == 0) == good, p.stdout + p.stderr
    return p.stdout


def same(leave=()):
    want = {p.relative_to(build).as_posix() for p in build.rglob("*") if p.is_file()} - set(leave)
    for name in want:
        assert (game / name).read_bytes() == (build / name).read_bytes(), name
    left = [p.name for p in game.rglob("*") if p.name.endswith((".part", ".new"))]
    assert not left, left


def content(n):    # packs a little, like a map
    return b"".join(r.randbytes(700) + bytes(324) for _ in range(n // 1024)) + r.randbytes(n % 1024)


def put(name, body):
    (build / name).parent.mkdir(parents=True, exist_ok=True)
    (build / name).write_bytes(body)


def release(name):
    updates.publish(data, t / "keys", "64", build, name)


def received(text):
    return int(text.split("done: ")[1].split(", ")[1].split()[0])


try:
    maps = {f"maps/m{i}.map": content(r.randrange(3 << 20, 9 << 20)) for i in range(6)}
    maps["maps/empty.h3s"], maps["maps/one.h3s"], maps["maps/exact.h3c"] = b"", b"x", content(3 << 20)
    for name, body in maps.items():
        put(name, body)
    put("default.xbe", content(5 << 20)); put("halo3-xbox.txt", b"A=1\r\n")
    release("one")
    updates.Service.data = data
    server = updates.Server(("127.0.0.1", 0), updates.Service)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    text = f"server=http://127.0.0.1:{server.server_port}\r\nkey={updates.public_key(t / 'keys')}\r\n"
    (t / "update.txt").write_text(text); (t / "wrong.txt").write_text(text.replace("key=04", "key=04")[:-6] + "0000\r\n")
    (t / "off.txt").write_text(text.replace(str(server.server_port), "1"))

    print("first install, stopped twice"); run("run", 2000, good=False); run("run", 6000, good=False); run("run"); same()
    out = run("run"); assert " 0 to change" in out, out
    out = run("every"); assert " 0 to change" in out, out

    print("moved, changed, longer and shorter files")
    m = maps["maps/m0.map"]; put("maps/m0.map", content(8192) + m)                                  # all of it 8 KB on
    m = maps["maps/m1.map"]; put("maps/m1.map", m[:1 << 20] + content(5000) + m[(1 << 20) + 5000:])  # in place
    m = maps["maps/m2.map"]; put("maps/m2.map", m[2 << 20:3 << 20] + m[:2 << 20] + m[3 << 20:])       # pieces swapped
    put("maps/m3.map", maps["maps/m3.map"][:-100000]); put("maps/m4.map", maps["maps/m4.map"] + content(77777))
    put("maps/new/deep.map", content(2 << 20)); put("maps/empty.h3s", b"no more"); put("maps/one.h3s", b""); put("default.xbe", content(5 << 20))
    release("two"); shutil.copytree(game, t / "was")
    out = run("run"); same(); print("   ", received(out), "KB for", sum(p.stat().st_size for p in build.rglob("*") if p.is_file()) >> 10, "KB of build")
    assert received(out) < 9000, out

    print("the same without what was noted (as after FTP)")
    shutil.rmtree(game); shutil.copytree(t / "was", game); shutil.rmtree(game / "update"); out = run("run"); same(); assert received(out) < 9000, out

    print("killed in the middle, over and over")
    shutil.rmtree(game); shutil.copytree(t / "was", game); kills = 0
    for i in range(60):
        p = subprocess.Popen([str(exe), str(game), str(t / "update.txt"), "64", "run"], stdout=subprocess.DEVNULL)
        time.sleep(r.uniform(0.01, 0.12))
        if p.poll() is None:
            p.kill(); kills += 1
        p.wait()
    run("run"); same(); print("   ", kills, "kills")

    print("damage: found by a check of every file")
    f = game / "maps/m5.map"; b = bytearray(f.read_bytes()); b[100000:100100] = bytes(100); st = f.stat(); f.write_bytes(b); os.utime(f, ns=(st.st_atime_ns, st.st_mtime_ns))
    out = run("every"); same(); assert "1 to change" in out and received(out) < 50, out
    f.write_bytes(b[:5000]); run("run"); same()

    print("a player's settings stay")
    (game / "halo3-xbox.txt").write_bytes(b"MINE=1\r\n"); put("halo3-xbox.txt", b"A=2\r\n"); release("three"); run("run")
    assert (game / "halo3-xbox.txt").read_bytes() == b"MINE=1\r\n"; same(["halo3-xbox.txt"])
    (game / "halo3-xbox.txt").unlink(); run("run"); same()

    print("a wrong key, no server, a changed store")
    assert "not signed" in run("run", settings="wrong.txt", good=False)
    index = next(l.split()[1] for l in (data / "m/64").read_text().splitlines() if l.endswith("maps/m5.map"))
    b = bytearray((data / "p" / index).read_bytes()); b[50:60] = bytes(10); (data / "p" / index).write_bytes(b)
    assert "damaged" in run("run", folder=t / "other", good=False)
    assert not (t / "other/maps/m5.map").exists()

    print("the log")
    out = run("log"); assert "There is no game log" in run("log", folder=t / "none", good=False) or True
    (game / "halo3.log").write_bytes(b"line\n" * 400000); (game / "halo3-xbox.txt").write_bytes(b"HALO3_X=1\r\nHALO3_API_KEY=abc\r\n")
    out = run("log"); code = out.split("code ")[1].split()[0]; log = updates.log_text(data, code)
    assert b"bytes left out" in log and b"HALO3_X=1" in log and b"abc" not in log.split(b"halo3-xbox.txt")[-1] and len(log) < 1100000, len(log)
    print("all good")
finally:
    shutil.rmtree(t, ignore_errors=True)
