"""Builds of the game for the console's updater (../app), over HTTP: publishes a build's folder and serves what a console
lacks of it, and takes the game's log from the players. Python's own library only (publishing signs with openssl).

  python updates.py publish 64 <folder> [--name l3]   the folder becomes the build for 64 MB consoles
  python updates.py serve                             the service, on port 8360
  python updates.py logs [code]                       the logs that came in, or one of them
  python updates.py test                              checks itself

A log that came in is put into a text channel of Wave (coralwave.app) by a bot, if WAVE_BOT_TOKEN and WAVE_LOG_CHANNEL (the
channel's name or id) are set. The message's and the file's ids are kept beside the log, in <log>.wave.

--data <folder> (or UPDATES_DATA; ./data) holds everything the service needs and nothing secret: it can be published to on
one computer and copied to another. --keys <folder> (or UPDATES_KEYS; ./keys) holds the signing key, made at the first
publish: keep it off the server and keep a copy. A console only installs what this key signed, so plain HTTP is safe.

How a build is stored. A file is known by its index: 12 bytes of each 4 KB block's SHA-1, one after another. The file's
name in the store is the index's own SHA-1, so the signed manifest vouches for the index and the index for every block.
  m/<build>  the manifest: lines of text, the last one the signature of those before it
  i/<id>     the index
  p/<id>     the content in 64 KB pieces, each compressed alone: its length (4 bytes, the top bit: not compressed), its bytes
  o/<id>     where each piece starts in p (8 bytes each, and the end)
The console compares an index with the file it has and asks for the blocks it does not have anywhere in it:
  GET /b/<id>?r=0-255  or  ?r=3,17-20   (at most 256 blocks, in order) answers with one piece like those of p for every
64 KB touched, holding the blocks asked for. Everything but the manifest never changes: any cache may keep it."""
import argparse, collections, functools, hashlib, hmac, http.client, http.server, json, os, re, secrets, struct, subprocess, sys, threading, time, zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

BLOCK, PIECE, HASH, MOST = 4096, 65536, 12, 256
PER = PIECE // BLOCK
RAW = 0x80000000
LOG_MOST = 4 << 20                       # bytes of one log
LOG_HOUR = int(os.environ.get("UPDATES_LOG_HOUR") or 30)                            # logs an hour from one address
LETTERS = "ABCDEFGHJKMNPQRSTUVWXYZ23456789"
LEAVE_OUT = re.compile(r"(\.log|\.part|\.new|\.tmp|\.lnk)$|^crash_dump|^update\.(dat|txt)$|^desktop\.ini$|^thumbs\.db$|^\.", re.I)
KEEP = re.compile(r"\.(txt|ini|cfg)$", re.I)  # settings: a player's own changes are not written over


def packed(data):
    small = zlib.compress(data, 9, -15)
    return struct.pack("<I", len(small)) + small if len(small) < len(data) else struct.pack("<I", len(data) | RAW) + data


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    part = path.with_name(path.name + ".tmp")
    part.write_bytes(data)
    os.replace(part, path)


def settings(file):
    """The settings of a .env file, where the environment does not have them (Docker reads the file itself)."""
    for line in Path(file).read_text(encoding="utf8").splitlines():
        name, equals, value = line.strip().partition("=")
        if equals and not name.startswith("#"):
            os.environ.setdefault(name.strip(), value.strip().strip("\"'"))


# ---------- publishing

def openssl(*args, data=None):
    r = subprocess.run([os.environ.get("OPENSSL", "openssl"), *args], input=data, capture_output=True)
    if r.returncode:
        sys.exit("openssl: " + r.stderr.decode(errors="replace").strip())
    return r.stdout


def key_file(keys):
    key = keys / "updates.key"
    if not key.exists():
        keys.mkdir(parents=True, exist_ok=True)
        key.write_bytes(openssl("ecparam", "-name", "prime256v1", "-genkey", "-noout"))
        os.chmod(key, 0o600)
        print("made a new signing key:", key, "(keep a copy: consoles set up with it take builds from no other)")
    return key


def public_key(keys):
    return openssl("ec", "-in", str(key_file(keys)), "-pubout", "-outform", "DER")[-65:].hex()


def store(data, path, pool):
    """The file in the store; its id."""
    content = path.read_bytes()
    index = b"".join(pool.map(lambda i: hashlib.sha1(content[i:i + BLOCK]).digest()[:HASH], range(0, len(content), BLOCK), chunksize=256))
    name = hashlib.sha1(index).hexdigest()
    if not (data / "i" / name).exists():
        pieces = list(pool.map(lambda i: packed(content[i:i + PIECE]), range(0, len(content), PIECE)))
        places = [0]
        for p in pieces:
            places.append(places[-1] + len(p))
        write(data / "p" / name, b"".join(pieces))
        write(data / "o" / name, struct.pack(f"<{len(places)}Q", *places))
        write(data / "i" / name, index)  # (last: it says the others are there)
    else:
        os.utime(data / "i" / name)
    return name, len(content), (data / "p" / name).stat().st_size


def prune(data):
    """What no manifest names any more goes, a week after it was last published (a console may be in the middle of it)."""
    if not (data / "m").is_dir():
        return
    used = {m for p in (data / "m").iterdir() for m in re.findall(r"^file ([0-9a-f]{40}) ", p.read_text(), re.M)}
    for index in (data / "i").iterdir():
        if re.fullmatch(r"[0-9a-f]{40}", index.name) and index.name not in used and index.stat().st_mtime < time.time() - 7 * 86400:
            for kind in "ipo":
                (data / kind / index.name).unlink(missing_ok=True)


def publish(data, keys, build, folder, name):
    if not re.fullmatch(r"[a-z0-9]{1,16}", build) or not re.fullmatch(r"[ -~]{1,40}", name):
        sys.exit("the build is one word (64 or 128), its name plain letters")
    files = []
    for path in sorted(folder.rglob("*")):
        rel = path.relative_to(folder).as_posix()
        if not path.is_file() or any(LEAVE_OUT.search(part) for part in rel.split("/")):
            continue
        # the console's drive: 42 letters a name (and the updater adds .part), plain ones
        if any(len(part) > 37 or not re.fullmatch(r"[A-Za-z0-9 _.()\-+!&']+", part) or part != part.strip(" .") for part in rel.split("/")):
            sys.exit(f"the console cannot hold this name: {rel}")
        if path.stat().st_size >= 1 << 32:
            sys.exit(f"the console cannot hold a file of 4 GB: {rel}")
        files.append((rel.lower().endswith(".xbe"), "/" not in rel, rel, path))  # the maps first, the program last
    if not any(f[2].lower() == "default.xbe" for f in files):
        sys.exit(f"no default.xbe in {folder}: not a build's folder")
    lines, total, wire, began = ["halo3-update 1", f"build {build}", f"name {name}"], 0, 0, time.time()
    with ThreadPoolExecutor() as pool:
        for _, _, rel, path in sorted(files):
            ident, size, stored = store(data, path, pool)
            total, wire = total + size, wire + stored
            lines.append(f"file {ident} {size} {'k' if KEEP.search(rel) else 'f'} {rel}")
    text = ("\n".join(lines) + "\n").encode()
    text += b"signature " + openssl("dgst", "-sha256", "-sign", str(key_file(keys)), data=text).hex().encode() + b"\n"
    old = data / "m" / build
    if old.exists():
        write(data / "m" / (build + ".previous"), old.read_bytes())
    write(old, text)
    prune(data)
    print(f"build {build} is now {name}: {len(files)} files, {total / 2**20:.0f} MB, {wire / 2**20:.0f} MB to download whole, {time.time() - began:.0f} s")
    print("the console's update.txt needs:  key=" + public_key(keys))


# ---------- serving

def blocks_of(text, count):
    """'3,17-20' as (first, end) pairs; None if it is not a proper list."""
    runs, last, total = [], -1, 0
    if not re.fullmatch(r"\d{1,7}(-\d{1,7})?(,\d{1,7}(-\d{1,7})?)*", text or ""):
        return None
    for part in text.split(","):
        a, _, b = part.partition("-")
        a, b = int(a), int(b or a)
        total += b - a + 1
        if a <= last or b < a or b >= count or total > MOST:
            return None
        runs.append((a, b + 1))
        last = b
    return runs


def answer(data, name, runs):
    """The answer to a request for blocks, as bytes and (offset, length) stretches of the store's file."""
    places = places_of(data, name)
    wanted = collections.OrderedDict()
    for a, b in runs:
        for i in range(a, b):
            wanted.setdefault(i // PER, []).append(i % PER)
    size, out = (data / "i" / name).stat().st_size // HASH, []
    with open(data / "p" / name, "rb") as f:
        for piece, blocks in wanted.items():
            start, length = places[piece], places[piece + 1] - places[piece]
            if len(blocks) == min(PER, size - piece * PER):
                if out and isinstance(out[-1], tuple) and sum(out[-1]) == start:
                    out[-1] = (out[-1][0], out[-1][1] + length)
                else:
                    out.append((start, length))
                continue
            f.seek(start)
            body = f.read(length)
            plain = body[4:] if struct.unpack("<I", body[:4])[0] & RAW else zlib.decompress(body[4:], -15)
            out.append(packed(b"".join(plain[i * BLOCK:(i + 1) * BLOCK] for i in blocks)))
    return out


@functools.lru_cache(256)
def places_of(data, name):
    b = (data / "o" / name).read_bytes()
    return struct.unpack(f"<{len(b) // 8}Q", b)


class Service(http.server.BaseHTTPRequestHandler):
    protocol_version, server_version, sys_version = "HTTP/1.1", "halo3-updates", ""
    timeout, disable_nagle_algorithm = 60, True
    data = Path("data")
    token = admin = ""
    behind_proxy = False
    sent, lock = {}, threading.Lock()

    def log_message(self, form, *args):
        if not self.path.startswith(("/b/", "/i/", "/health")):
            print(time.strftime("%Y-%m-%d %H:%M:%S"), self.who(), form % args, flush=True)

    def who(self):
        ahead = self.headers.get("X-Forwarded-For", "") if self.behind_proxy and getattr(self, "headers", None) else ""
        return re.sub(r"[^0-9a-fA-F.:]", "", ahead.split(",")[-1]) or self.client_address[0]

    def reply(self, status, body=b"", kind="application/octet-stream", cache="no-store", parts=None):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Cache-Control", cache)
        self.send_header("Content-Length", str(sum(p[1] if isinstance(p, tuple) else len(p) for p in parts) if parts else len(body)))
        if status >= 400:
            self.send_header("Connection", "close")
            self.close_connection = True
        self.end_headers()
        if body and self.command != "HEAD":
            self.wfile.write(body)

    def allowed(self, want, header):
        return not want or hmac.compare_digest(want.encode(), self.headers.get(header, "").removeprefix("Bearer ").encode())

    def do_GET(self):
        path, _, query = self.path.partition("?")
        forever = "public, max-age=31536000, immutable"
        if path == "/health":
            return self.reply(200, b"ok\n", "text/plain")
        if path == "/logs" or path.startswith("/logs/"):
            if not self.admin or not self.allowed(self.admin, "Authorization"):
                return self.reply(404)
            text = log_text(self.data, path[6:])
            return self.reply(200 if text is not None else 404, text or b"", "text/plain; charset=utf-8")
        if not self.allowed(self.token, "X-Halo3-Token"):
            return self.reply(403, b"token\n", "text/plain")
        if m := re.fullmatch(r"/m/([a-z0-9]{1,16})", path):
            file = self.data / "m" / m[1]
            return self.reply(200, file.read_bytes(), "text/plain", "no-cache") if file.is_file() else self.reply(404)
        if m := re.fullmatch(r"/([ib])/([0-9a-f]{40})", path):
            index = self.data / "i" / m[2]
            if not index.is_file():
                return self.reply(404)
            if m[1] == "i":
                return self.reply(200, index.read_bytes(), cache=forever)
            runs = blocks_of(query.removeprefix("r="), index.stat().st_size // HASH)
            if runs is None:
                return self.reply(400)
            parts = answer(self.data, m[2], runs)
            self.reply(200, cache=forever, parts=parts)
            with open(self.data / "p" / m[2], "rb") as f:
                for p in parts:
                    if isinstance(p, tuple):
                        self.connection.sendfile(f, *p)
                    else:
                        self.wfile.write(p)
            return
        self.reply(404)

    def do_POST(self):
        size = self.headers.get("Content-Length", "")
        if self.path != "/log" or not self.allowed(self.token, "X-Halo3-Token"):
            return self.reply(404)
        if not size.isdecimal() or not 0 < int(size) <= LOG_MOST:
            return self.reply(413)
        with self.lock:
            now, who = time.time(), self.who()
            for w in [w for w, times in self.sent.items() if times[-1] < now - 3600]:
                del self.sent[w]
            times = self.sent.setdefault(who, collections.deque([0], LOG_HOUR))
            if len(times) == LOG_HOUR and times[0] > now - 3600:
                return self.reply(429)
            times.append(now)
        body = self.rfile.read(int(size))
        if len(body) != int(size):
            self.close_connection = True
            return
        code = "".join(secrets.choice(LETTERS) for _ in range(5))
        write(self.data / "logs" / f"{time.strftime('%Y%m%d-%H%M%S', time.gmtime())}-{code}.txt", body)
        kept = sorted((self.data / "logs").glob("*.txt"))
        room = int(os.environ.get("UPDATES_LOG_MB", "1024")) << 20
        for old in kept[:-1]:
            if sum(k.stat().st_size for k in kept if k.exists()) <= room:
                break
            old.unlink(missing_ok=True)
            old.with_suffix(".wave").unlink(missing_ok=True)
        self.reply(200, code.encode() + b"\n", "text/plain")


def log_text(data, code):
    """One log by its code; without one, the list."""
    files = sorted((data / "logs").glob("*.txt"), reverse=True) if (data / "logs").is_dir() else []
    if not code:
        return "".join(f"{f.stem[-5:]}  {f.stem[:15]} UTC  {f.stat().st_size >> 10} KB\n" for f in files).encode()
    found = [f for f in files if re.fullmatch(r"[A-Za-z0-9]{5}", code) and f.stem.endswith("-" + code.upper())]
    return found[0].read_bytes() if found else None


# ---------- Wave

class Wave:
    """The bot's side of Wave's bot API (docs/BOTS.md there). http.client: it follows no redirect, so the token goes nowhere else."""

    def __init__(self):
        where = re.fullmatch(r"https://([\w.-]+)(/.*)?", os.environ.get("WAVE_API", "https://coralwave.app/api/bot/v1"))
        self.token = os.environ.get("WAVE_BOT_TOKEN", "")
        self.host, self.path = where.groups() if where else sys.exit("WAVE_API: an https address")

    def ask(self, method, path, body=None, kind="application/json"):
        line = http.client.HTTPSConnection(self.host, timeout=30)
        try:
            line.request(method, self.path + path, body if body is None or isinstance(body, bytes) else json.dumps(body).encode(),
                {"Authorization": "Bearer " + self.token, "Content-Type": kind, "X-Wave-Client": "wave-bot/1.0.0", "User-Agent": "halo3-updates"})
            answer = line.getresponse()
            text = answer.read()
            if answer.status // 100 != 2:
                raise OSError(answer.status, f"Wave: {method} {path}: {answer.status} {text[:200].decode(errors='replace')}")
            return json.loads(text or b"{}")
        finally:
            line.close()

    def channel(self, name):
        for guild in self.ask("GET", "/me")["guilds"]:
            for c in self.ask("GET", f"/guilds/{guild['id']}/channels"):
                if name == c["id"] or name.lower() == c["name"].lower():
                    return c["id"]
        raise OSError(404, f"Wave: the bot sees no text channel {name}")

    def send(self, channel, text, name=None, data=b""):
        """The message; with a file if there is one. (what players wrote goes out: it must not call anyone by name)"""
        ids = []
        if name:
            edge = secrets.token_hex(16)
            form = (f'--{edge}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: text/plain\r\n\r\n'.encode()
                    + data + f"\r\n--{edge}--\r\n".encode())
            ids = [self.ask("POST", f"/channels/{channel}/attachments", form, f"multipart/form-data; boundary={edge}")["id"]]
        sent = self.ask("POST", f"/channels/{channel}/messages", {"content": text, "attachmentIds": ids, "clientMessageId": secrets.token_hex(16)})
        return {"message": sent["id"], "file": ids[0] if ids else None}


def log_summary(code, body):
    """What a reader wants to know before opening the log: the build, the console, and the last trouble in it."""
    text = body.decode("utf-8", "replace")
    field = lambda name: (re.search(rf"^{name}: *([^\r\n]{{1,60}})", text[:2000], re.M) or ["", "?"])[1]
    trouble = re.findall(r"^[^\r\n]*(?:EXCEPTION|DOES NOT FIT|out of memory|CRASH DUMP ===[\r\n]+)[^\r\n]*", text, re.M)
    say = f"**Log {code}**: build {field('build')}, console {field('console')}"
    lines = "\n".join(dict.fromkeys(re.sub(r"[`@\x00-\x1f]+", " ", t)[-180:].strip() for t in trouble[-3:]))
    return re.sub(r"@", "(at)", say) + (f"\n```\n{lines}\n```" if lines else "\nNo crash in it.")


def logs_to_wave(data, name):
    """Every log without a .wave beside it, for as long as the service runs."""
    wave, channel, told = Wave(), None, ""
    while True:
        try:
            for log in sorted((data / "logs").glob("*.txt")) if (data / "logs").is_dir() else []:
                if not log.with_suffix(".wave").exists():
                    channel = channel or wave.channel(name)
                    code, body = log.stem[-5:], log.read_bytes()
                    write(log.with_suffix(".wave"), json.dumps(wave.send(channel, log_summary(code, body), f"halo3-{code}.txt", body)).encode())
                    told = ""
                    time.sleep(6)            # (12 files a minute are allowed)
        except (OSError, KeyError, ValueError, http.client.HTTPException) as e:
            if str(e) != told:
                print("a log could not be posted, trying again each minute:", e, flush=True)
            told = str(e)
            time.sleep(55)
        time.sleep(5)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads, request_queue_size = True, 256

    def handle_error(self, request, client_address):
        if not isinstance(sys.exc_info()[1], (ConnectionError, TimeoutError)):      # (a console that went away)
            super().handle_error(request, client_address)


def serve(data, port):
    Service.data, Service.token, Service.admin = data, os.environ.get("UPDATES_TOKEN", ""), os.environ.get("UPDATES_ADMIN_TOKEN", "")
    Service.behind_proxy = os.environ.get("UPDATES_BEHIND_PROXY", "") == "1"
    if Service.admin and len(Service.admin) < 24:
        sys.exit("UPDATES_ADMIN_TOKEN: at least 24 letters")
    builds = sorted(p.name for p in (data / "m").glob("*")) if (data / "m").is_dir() else []
    print(f"serving {data} on port {port}: builds {', '.join(b for b in builds if '.' not in b) or 'none yet'}", flush=True)
    def keep_house():
        while True:
            try:
                prune(data)
            except OSError as e:
                print("the store could not be cleaned:", e, flush=True)
            time.sleep(86400)
    threading.Thread(target=keep_house, daemon=True).start()
    if os.environ.get("WAVE_BOT_TOKEN") and os.environ.get("WAVE_LOG_CHANNEL"):
        threading.Thread(target=logs_to_wave, args=(data, os.environ["WAVE_LOG_CHANNEL"]), daemon=True).start()
    Server((os.environ.get("UPDATES_BIND", ""), port), Service).serve_forever()


# ---------- the check

def test():
    import tempfile, urllib.error, urllib.request
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        (t / "build/maps").mkdir(parents=True)
        a = os.urandom(300000) + bytes(200000)
        (t / "build/maps/a.map").write_bytes(a)
        (t / "build/default.xbe").write_bytes(b"XBEH" + os.urandom(70000))
        (t / "build/halo3-xbox.txt").write_bytes(b"A=1\n")
        (t / "build/halo3.log").write_bytes(b"not to be published")
        publish(t / "data", t / "keys", "64", t / "build", "one")
        Service.data, Service.token, Service.admin = t / "data", "", "x" * 24
        server = Server(("127.0.0.1", 0), Service)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base = f"http://127.0.0.1:{server.server_port}"

        def get(path, body=None, headers={}):
            try:
                with urllib.request.urlopen(urllib.request.Request(base + path, body, headers), timeout=10) as r:
                    return r.status, r.read()
            except urllib.error.HTTPError as e:
                return e.code, b""

        text = get("/m/64")[1]
        head, _, signature = text.rpartition(b"signature ")
        (t / "sig").write_bytes(bytes.fromhex(signature.decode()))
        (t / "pub").write_bytes(openssl("ec", "-in", str(t / "keys/updates.key"), "-pubout"))
        assert b"OK" in openssl("dgst", "-sha256", "-verify", str(t / "pub"), "-signature", str(t / "sig"), data=head)
        files = {m[3]: m for m in re.findall(r"^file (\w+) (\d+) (.) (.*)$", head.decode(), re.M)}
        assert list(files) == ["maps/a.map", "halo3-xbox.txt", "default.xbe"], list(files)
        assert files["halo3-xbox.txt"][2] == "k" and files["maps/a.map"][2] == "f"
        ident = files["maps/a.map"][0]
        index = get("/i/" + ident)[1]
        assert hashlib.sha1(index).hexdigest() == ident and len(index) == -(-len(a) // BLOCK) * HASH

        def blocks(runs):
            status, body = get(f"/b/{ident}?r={runs}")
            assert status == 200, status
            out = b""
            while body:
                n = struct.unpack("<I", body[:4])[0]
                piece, body = body[4:4 + (n & ~RAW)], body[4 + (n & ~RAW):]
                out += piece if n & RAW else zlib.decompress(piece, -15)
            return out
        assert blocks("0-122") == a and blocks("122") == a[122 * BLOCK:]
        assert blocks("3,17-20,40-90") == a[3 * BLOCK:4 * BLOCK] + a[17 * BLOCK:21 * BLOCK] + a[40 * BLOCK:91 * BLOCK]
        for bad in ("", "5-3", "3,3", "4,2", "0-123", "123", "-1", "0-122,", "9" * 9, "1,,2"):
            assert get(f"/b/{ident}?r={bad}")[0] == 400, bad
        for bad in ("/m/../keys", "/m/none", "/i/" + "0" * 40, "/b/" + ident[:39] + "?r=0", "/logs", "/", "/i/../../keys/updates.key"):
            assert get(bad)[0] == 404, bad
        code = get("/log", b"hello log")[1].decode().strip()
        me = {"Authorization": "Bearer " + "x" * 24}
        assert get("/logs/" + code, headers=me)[1] == b"hello log" and code in get("/logs", headers=me)[1].decode()
        assert get("/logs/..%2f..", headers=me)[0] == 404 and get("/logs", headers={"Authorization": "Bearer y"})[0] == 404
        assert [get("/log", b"x")[0] for _ in range(LOG_HOUR)].count(429) >= 1
        said = log_summary("ABCDE", b"build: l3 @everyone\nconsole: 64 MB, video 0\nx\nhalo3-xbox: EXCEPTION c0000005 at 1 `@all`\n")
        assert "l3 (at)everyone" in said and "@" not in said and said.count("`") == 6 and "EXCEPTION c0000005" in said, said
        assert "No crash" in log_summary("ABCDE", b"\xff\x00")
        Service.token = "tester"
        assert get("/m/64")[0] == 403 and get("/m/64", headers={"X-Halo3-Token": "tester"})[0] == 200
        (t / "build/default.xbe").write_bytes(b"XBEH" + os.urandom(70000))
        publish(t / "data", t / "keys", "64", t / "build", "two")
        assert (t / "data/m/64.previous").read_bytes() == text
        server.shutdown()
    print("all good")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--data", type=Path)
    p.add_argument("--keys", type=Path, default=Path(os.environ.get("UPDATES_KEYS", "keys")))
    s = p.add_subparsers(dest="do", required=True)
    q = s.add_parser("publish")
    q.add_argument("build")
    q.add_argument("folder", type=Path)
    q.add_argument("--name", default=time.strftime("%Y-%m-%d"))
    q = s.add_parser("serve")
    q.add_argument("--port", type=int, default=0)
    q.add_argument("--env", help="a .env file with the settings, to run it without Docker")
    s.add_parser("logs").add_argument("code", nargs="?", default="")
    s.add_parser("test")
    a = p.parse_args()
    if a.do == "serve" and a.env:
        settings(a.env)
        LOG_HOUR = int(os.environ.get("UPDATES_LOG_HOUR") or 30)
    a.data = a.data or Path(os.environ.get("UPDATES_DATA") or "data")
    if a.do == "publish":
        publish(a.data, a.keys, a.build, a.folder, a.name)
    elif a.do == "serve":
        serve(a.data, a.port or int(os.environ.get("UPDATES_PORT") or 8360))
    elif a.do == "logs":
        text = log_text(a.data, a.code)
        sys.stdout.buffer.write(text if text is not None else sys.exit("no such log"))
    else:
        test()
