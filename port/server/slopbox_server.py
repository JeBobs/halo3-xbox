#!/usr/bin/env python3
"""A SlopBox Live server of one's own for halo3-xbox: what port/sdk/online/live.c (HTTP + JSON) and lan.c (the H3RL
relay over UDP) talk to. Python 3.9 or later, nothing to install. How to run it and connect: README.md beside this file.

    python slopbox_server.py [--port 4000] [--relay-port 3075] [--data slopbox_accounts.json]
                             [--cert fullchain.pem --key privkey.pem]

HTTP: accounts, who is online, sessions, invites. UDP: introduces consoles to each other (hole punching), carries their
game traffic when they cannot reach each other directly, and passes System Link's broadcasts on to every console, so a
game hosted as System Link shows in everybody's System Link list.

Everyone with an account here is everyone else's friend: it is a server for a group of people, not for the public.
"""
# ponytail: one process, one lock, sessions in memory (only accounts are saved); fine for some hundreds of players.
# Not kept: statistics and ranks (accepted, answered empty). Not offered: matchmaking playlists (no title servers).
import argparse
import base64
import hashlib
import hmac
import json
import os
import re
import secrets
import socket
import ssl
import struct
import sys
import threading
import time
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

TITLE = "4D5307E6"
ONLINE_SECONDS = 60          # a player or console that has not been heard from for this long is gone (they call every 15)
INVITE_SECONDS = 600
TICKET_SECONDS = 3600
BODY_LIMIT = 64 * 1024
CONNECTIONS_PER_ADDRESS = 32
CONNECTIONS = 512
ACCOUNTS = 10000
SIGNUPS_PER_HOUR = 20        # from one address
SESSIONS_PER_PLAYER = 8
GUEST_BITS = 3 << 54         # live.c numbers a console's guests in these bits of its player's XUID
MATCHMAKING = 0x08           # XSESSION_CREATE_USES_MATCHMAKING

XUID = re.compile(r"[0-9A-Fa-f]{16}\Z")
GAMERTAG = re.compile(r"[A-Za-z0-9](?:[A-Za-z0-9 ]{0,13}[A-Za-z0-9])?\Z")


class Error(Exception):
    def __init__(self, status, text):
        super().__init__(text)
        self.status = status


def log(*words):
    print(time.strftime("%H:%M:%S"), *words, flush=True)


# ---- what a request holds, checked

def hex16(value):
    if not isinstance(value, str) or not XUID.match(value):
        raise Error(400, "expected 16 hex digits")
    return value.upper()


def number(body, key, low, high):
    value = body.get(key)
    if type(value) is not int or not low <= value <= high:
        raise Error(400, f"{key} is invalid")
    return value


def blob(body, key, size):
    try:
        if len(base64.b64decode(body[key], validate=True)) == size:
            return body[key]
    except (KeyError, TypeError, ValueError):
        pass
    raise Error(400, f"{key} is invalid")


def items(body, key, limit):
    value = body.get(key, [])
    if not isinstance(value, list) or len(value) > limit:
        raise Error(400, f"{key} is invalid")
    return value


def table(body, key):
    """properties or contexts, by id"""
    out = {}
    for item in items(body, key, 128):
        if not isinstance(item, dict) or not re.match(r"[0-9A-Fa-f]{8}\Z", str(item.get("id"))) \
                or type(item.get("value")) not in (int, float):
            raise Error(400, f"{key} is invalid")
        out[item["id"].upper()] = item["value"]
    return out


class Live:
    """The accounts (kept in a file) and everything that is only true now. Every method is called under self.lock."""

    def __init__(self, path):
        self.lock = threading.RLock()
        self.path = path
        self.accounts = {}           # xuid: {"gamertag", "token" (its SHA-256)}
        self.key = secrets.token_hex(32)
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                saved = json.load(f)
            self.accounts, self.key = saved["accounts"], saved["key"]
        self.by_token = {a["token"]: x for x, a in self.accounts.items()}
        self.by_name = {self.plain(a["gamertag"]): x for x, a in self.accounts.items()}
        self.players = {}            # xuid (guests' too): {"machine", "seen"}
        self.sessions = {}           # id: see session_create
        self.invites = {}            # id: {"to", "from", "class", "session", "time"}
        self.signups = {}            # address: the times

    @staticmethod
    def plain(gamertag):
        return gamertag.replace(" ", "").lower()

    @staticmethod
    def digest(token):
        return hashlib.sha256(token.encode()).hexdigest()

    def save(self):
        temporary = self.path + ".tmp"
        with open(os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w", encoding="utf-8") as f:
            json.dump({"key": self.key, "accounts": self.accounts}, f, indent=1)
            f.flush()
            os.fsync(f.fileno())
        os.replace(temporary, self.path)

    def online(self, xuid):
        player = self.players.get(xuid)
        return player is not None and time.monotonic() - player["seen"] < ONLINE_SECONDS

    def tidy(self):
        now = time.monotonic()
        self.players = {x: p for x, p in self.players.items() if now - p["seen"] < ONLINE_SECONDS}
        # a session outlives its host's silence for a while: the others may be migrating it
        self.sessions = {i: s for i, s in self.sessions.items()
                         if any(self.online(x) for x in [s["host"], *s["members"]]) or now - s["time"] < ONLINE_SECONDS}
        self.invites = {i: v for i, v in self.invites.items() if now - v["time"] < INVITE_SECONDS}
        self.signups = {a: t for a, t in self.signups.items() if now - t[-1] < 3600}

    # ---- accounts and players

    def account_post(self, me, body, address):
        if me:       # signing in again
            return 200, {"xuid": me, "gamertag": self.accounts[me]["gamertag"]}
        gamertag = body.get("gamertag")
        if not isinstance(gamertag, str) or not GAMERTAG.match(gamertag):
            raise Error(400, "gamertag is invalid: 1-15 letters, digits and spaces")
        if self.plain(gamertag) in self.by_name:
            raise Error(409, "gamertag is taken")
        now = time.monotonic()
        times = [t for t in self.signups.get(address, []) if now - t < 3600]
        if len(times) >= SIGNUPS_PER_HOUR or len(self.accounts) >= ACCOUNTS:
            raise Error(429, "too many new accounts, try again later")
        self.signups[address] = times + [now]
        while True:
            xuid = f"{0x0009 << 48 | secrets.randbits(48):016X}"
            if xuid not in self.accounts:
                break
        token = secrets.token_urlsafe(32)
        self.accounts[xuid] = {"gamertag": gamertag, "token": self.digest(token)}
        self.by_token[self.accounts[xuid]["token"]] = xuid
        self.by_name[self.plain(gamertag)] = xuid
        self.save()
        log("new account:", gamertag)
        return 201, {"xuid": xuid, "gamertag": gamertag, "token": token}

    def player_post(self, me, body):
        xuid = hex16(body.get("xuid"))
        machine = hex16(body.get("machineId"))
        if me is None:   # a guest, sent without a token: its player must be online on the same console
            sponsor = f"{int(xuid, 16) & ~GUEST_BITS:016X}"
            if sponsor == xuid or not self.online(sponsor) or self.players[sponsor]["machine"] != machine:
                raise Error(401, "sign in first")
        elif xuid != me:
            raise Error(403, "not this account")
        elif not self.online(me):
            log(self.accounts[me]["gamertag"], "is online")
        if body.get("newInstance") is True and me:
            self.sessions = {i: s for i, s in self.sessions.items() if s["host"] != me}
        self.players[xuid] = {"machine": machine, "seen": time.monotonic()}
        return 200, {}

    def ticket_post(self, me, body):
        until = int(time.time()) + TICKET_SECONDS
        return 200, {"ticket": f"{until}.{self.ticket_mark(me, until)}", "ttlSeconds": TICKET_SECONDS}

    def ticket_mark(self, xuid, until):
        return hmac.new(bytes.fromhex(self.key), f"{xuid}.{until}".encode(), hashlib.sha256).hexdigest()

    def ticket_good(self, xuid, ticket):
        until, _, mark = ticket.partition(".")
        return (until.isascii() and until.isdigit() and len(until) < 12 and int(until) > time.time()
                and xuid in self.accounts and hmac.compare_digest(mark.encode(), self.ticket_mark(xuid, until).encode()))

    # ---- sessions

    def session(self, sid):
        found = self.sessions.get(hex16(sid))
        if found is None:
            raise Error(404, "no such session")
        return found

    def hosted(self, me, sid):
        found = self.session(sid)
        if found["host"] != me:
            raise Error(403, "only the host may do that")
        return found

    @staticmethod
    def used(session):
        """filled public and private slots: a private place that is not free becomes a public one"""
        private = min(sum(session["members"].values()), session["private"])
        return len(session["members"]) - private, private

    def view(self, sid, session):
        public, private = self.used(session)
        return {"sessionId": sid, "xnaddr": session["xnaddr"], "xnkey": session["xnkey"],
                "openPublicSlots": max(0, session["public"] - public), "openPrivateSlots": session["private"] - private,
                "filledPublicSlots": public, "filledPrivateSlots": private}

    def session_create(self, me, body):
        sid = hex16(body.get("sessionId"))
        old = self.sessions.get(sid)
        if old and old["host"] != me:
            raise Error(409, "the session exists")
        if not old and sum(s["host"] == me for s in self.sessions.values()) >= SESSIONS_PER_PLAYER:
            raise Error(429, "too many sessions")
        self.sessions[sid] = {
            "host": me, "time": time.monotonic(), "members": {}, "qos": True, "flags": number(body, "flags", 0, 2**32 - 1),
            "xnaddr": blob(body, "xnaddr", 36), "xnkey": blob(body, "xnkey", 16),
            "public": number(body, "publicSlots", 0, 64), "private": number(body, "privateSlots", 0, 64),
            "properties": table(body, "properties"), "contexts": table(body, "contexts")}
        return 201, {"sessionId": sid}

    def session_get(self, me, body, sid):
        return 200, self.view(hex16(sid), self.session(sid))

    def session_delete(self, me, body, sid):
        self.hosted(me, sid)
        del self.sessions[hex16(sid)]
        return 200, {}

    def session_modify(self, me, body, sid):
        session = self.hosted(me, sid)
        if "qosEnabled" in body:
            session["qos"] = body["qosEnabled"] is True
        else:
            session.update(flags=number(body, "flags", 0, 2**32 - 1), public=number(body, "publicSlots", 0, 64),
                           private=number(body, "privateSlots", 0, 64))
        return 200, {}

    def session_properties(self, me, body, sid):
        session = self.hosted(me, sid)
        for key in ("properties", "contexts"):
            merged = {**session[key], **table(body, key)}
            if len(merged) > 256:
                raise Error(400, f"too many {key}")
            session[key] = merged
        return 200, {}

    def session_join(self, me, body, sid):
        session, members = self.session(sid), {}
        for player in items(body, "players", 64):
            if not isinstance(player, dict):
                raise Error(400, "players is invalid")
            members[hex16(player.get("xuid"))] = player.get("private") is True
        if session["host"] != me and any(int(x, 16) & ~GUEST_BITS != int(me, 16) for x in members):
            raise Error(403, "only the host may add others")
        members = {**session["members"], **members}
        if len(members) > session["public"] + session["private"]:
            raise Error(409, "the session is full")
        session["members"] = members
        return 200, {}

    def session_leave(self, me, body, sid):
        session = self.session(sid)
        xuids = [hex16(x) for x in items(body, "xuids", 64)]
        if session["host"] != me and any(int(x, 16) & ~GUEST_BITS != int(me, 16) for x in xuids):
            raise Error(403, "only the host may remove others")
        for xuid in xuids:
            session["members"].pop(xuid, None)
        return 200, {}

    def session_start(self, me, body, sid):
        self.hosted(me, sid)
        return 200, {}

    session_end = session_start

    def session_migrate(self, me, body, sid):
        session = self.session(sid)
        if me != session["host"] and me not in session["members"]:
            raise Error(403, "not in the session")
        session.update(host=me, xnaddr=blob(body, "xnaddr", 36), xnkey=blob(body, "xnkey", 16), time=time.monotonic())
        return 200, {}

    def session_arbitration(self, me, body, sid):
        machines, session = {}, self.session(sid)
        for xuid in session["members"]:
            if self.online(xuid):
                machines.setdefault(self.players[xuid]["machine"], []).append(xuid)
        return 200, {"totalPlayers": sum(map(len, machines.values())),
                     "machines": [{"machineId": m, "players": x} for m, x in machines.items()]}

    def session_stats(self, me, body, sid):
        self.session(sid)
        return 200, {}

    def session_search(self, me, body):
        limit, players = number(body, "maxResults", 0, 2**32 - 1), max(1, number(body, "numUsers", 0, 64))
        wanted, out = table(body, "contexts"), []
        for sid, session in self.sessions.items():
            view = self.view(sid, session)
            if (session["qos"] and session["flags"] & MATCHMAKING and session["host"] != me
                    and view["openPublicSlots"] >= players and self.online(session["host"])
                    and all(session["contexts"].get(k, v) == v for k, v in wanted.items())):
                out.append(view)
        return 200, {"sessions": out[:min(limit, 50)]}

    def servers_get(self, me, body):
        return 200, {"servers": []}

    def stats_read(self, me, body):
        specs = [s for s in items(body, "specs", 256) if isinstance(s, dict)]
        return 200, {"views": [{"viewId": number(s, "viewId", 0, 2**32 - 1), "rows": []} for s in specs]}

    # ---- friends and invites (the PC port's Guide)

    def friends_get(self, me, body):
        others = [{"xuid": x, "gamertag": a["gamertag"], "online": self.online(x)}
                  for x, a in self.accounts.items() if x != me]
        others.sort(key=lambda f: (not f["online"], f["gamertag"].lower()))
        return 200, {"friends": others[:100]}

    def invite_send(self, me, body):
        session = body.get("session")
        if not isinstance(session, dict):
            raise Error(400, "session is invalid")
        session = {"sessionId": hex16(session.get("sessionId")), "xnaddr": blob(session, "xnaddr", 36),
                   "xnkey": blob(session, "xnkey", 16)}
        for xuid in {hex16(x) for x in items(body, "to", 16)} & self.accounts.keys():
            mine = [i for i, v in self.invites.items() if v["to"] == xuid and v["from"] == me]
            for old in mine:         # the newest invite from a player replaces the last
                del self.invites[old]
            self.invites[secrets.token_hex(8)] = {"to": xuid, "from": me, "class": number(body, "sessionClass", 1, 2),
                                                  "session": session, "time": time.monotonic()}
        return 200, {}

    def invites_poll(self, me, body):
        return 200, {"invites": [{"id": i, "from": v["from"], "fromGamertag": self.accounts[v["from"]]["gamertag"],
                                  "sessionClass": v["class"], "session": v["session"]}
                                 for i, v in self.invites.items() if v["to"] == me][:16]}

    def invite_ack(self, me, body):
        if self.invites.get(str(body.get("id")), {}).get("to") == me:
            del self.invites[body["id"]]
        return 200, {}


SESSIONS = rf"/xlive/v1/titles/{TITLE}/sessions"
ROUTES = [(method, re.compile(path + r"\Z"), name) for method, path, name in [
    ("POST", r"/xlive/v1/players", "player_post"),
    ("POST", r"/xlive/v1/relay/ticket", "ticket_post"),
    ("GET", rf"/xlive/v1/titles/{TITLE}/servers", "servers_get"),
    ("POST", rf"/xlive/v1/titles/{TITLE}/stats/read", "stats_read"),
    ("GET", r"/xlive/v1/friends", "friends_get"),
    ("POST", r"/xlive/v1/invites/send", "invite_send"),
    ("GET", r"/xlive/v1/invites/poll", "invites_poll"),
    ("POST", r"/xlive/v1/invites/ack", "invite_ack"),
    ("POST", SESSIONS, "session_create"),
    ("POST", SESSIONS + r"/search", "session_search"),
    ("GET", SESSIONS + r"/([0-9A-Fa-f]{16})", "session_get"),
    ("DELETE", SESSIONS + r"/([0-9A-Fa-f]{16})", "session_delete"),
] + [("POST", SESSIONS + r"/([0-9A-Fa-f]{16})/" + what, "session_" + what)
     for what in ("modify", "properties", "join", "leave", "start", "end", "migrate", "arbitration", "stats")]]
WITHOUT_ACCOUNT = {"player_post", "servers_get"}     # (player_post: guests, checked there)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version, sys_version = "slopbox", ""
    timeout = 30                 # an idle connection (the console keeps one for 18 s)
    disable_nagle_algorithm = True
    wbufsize = 1 << 16

    def answer(self):
        try:
            status, reply = self.route()
        except Error as e:
            status, reply = e.status, {"error": str(e)}
            self.close_connection |= status in (411, 413)
        data = json.dumps(reply, separators=(",", ":")).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    do_GET = do_POST = do_DELETE = answer

    def route(self):
        live, path = self.server.live, self.path.partition("?")[0]
        # the body first, whatever the answer: the connection is used again
        length = self.headers.get("Content-Length", "0")
        if "Transfer-Encoding" in self.headers or not (length.isascii() and length.isdigit()):
            raise Error(411, "a Content-Length is required")
        if len(length) > 9 or int(length) > BODY_LIMIT:
            raise Error(413, "too large")
        data = self.rfile.read(int(length))
        try:
            body = json.loads(data) if data else {}
        except (ValueError, RecursionError):
            body = None
        if not isinstance(body, dict):
            raise Error(400, "the body is not a JSON object")
        scheme, _, token = self.headers.get("Authorization", "").partition(" ")
        with live.lock:
            if self.command == "GET" and path == "/":
                live.tidy()
                return 200, {"server": "slopbox", "playersOnline": len(live.players),
                             "consolesOnRelay": self.server.relay.count()}
            me = live.by_token.get(live.digest(token)) if scheme == "Bearer" else None
            if token and me is None:
                raise Error(401, "the token is not known here")
            if self.command == "POST" and path == "/xlive/v1/accounts":
                return live.account_post(me, body, self.client_address[0])
            for method, pattern, name in ROUTES:
                match = pattern.match(path)
                if match and method == self.command:
                    if me is None and name not in WITHOUT_ACCOUNT:
                        raise Error(401, "sign in first")
                    return getattr(live, name)(me, body, *match.groups())
        raise Error(404, "not found")

    def log_message(self, format, *args):
        if self.server.verbose:
            log(self.client_address[0], ascii(format % args))


class Server(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 64

    def __init__(self, address, live, relay, verbose):
        super().__init__(address, Handler)
        self.live, self.relay, self.verbose = live, relay, verbose
        self.open, self.open_lock = Counter(), threading.Lock()

    def verify_request(self, request, client_address):
        with self.open_lock:
            if self.open[client_address[0]] >= CONNECTIONS_PER_ADDRESS or self.open.total() >= CONNECTIONS:
                return False
            self.open[client_address[0]] += 1
        return True

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            with self.open_lock:
                self.open[client_address[0]] -= 1
                self.open += Counter()       # (drops the zeros)

    def handle_error(self, request, client_address):
        if not isinstance(sys.exc_info()[1], OSError):   # a connection that went away is nothing to report
            super().handle_error(request, client_address)


class Relay:
    """lan.c's H3RL over UDP. A console registers with a ticket of its account; only then does anything go out for it,
    and only from the address it registered from."""
    REGISTER, REGISTER_ACK, PUNCH_REQUEST, PUNCH_PEER, DATA = 1, 2, 3, 4, 7
    HEAD = struct.Struct(">IBB6s")
    MAGIC, FRAME_MAGIC = 0x4833524C, b"H3SL"
    EVERYONE, BROADCAST_KIND = b"\xff" * 6, 3
    DATAGRAM_LIMIT = 18 + 1500
    RATE, BROADCAST_RATE = 3000, 40     # datagrams a second from one console; twice that at once

    def __init__(self, address, live):
        self.live = live
        self.consoles = {}      # mac: [address, xuid, seen, datagrams left, broadcasts left, counted at]
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        if hasattr(socket, "SIO_UDP_CONNRESET"):
            self.socket.ioctl(socket.SIO_UDP_CONNRESET, False)
        self.socket.bind(address)

    def count(self):
        now = time.monotonic()
        return sum(now - c[2] < ONLINE_SECONDS for c in list(self.consoles.values()))

    def send(self, data, address):
        try:
            self.socket.sendto(data, address)
        except OSError:
            pass        # a full buffer or no route: lost, as datagrams are

    def run(self):
        while True:
            try:
                data, address = self.socket.recvfrom(2048)
            except ConnectionError:
                continue    # Windows: an earlier datagram's destination had no such port
            except OSError:
                return      # closed
            self.receive(data, address, time.monotonic())

    def receive(self, data, address, now):
        if not 18 <= len(data) <= self.DATAGRAM_LIMIT:
            return
        magic, version, kind, mac = self.HEAD.unpack_from(data)
        if magic != self.MAGIC or version != 1:
            return
        if kind == self.REGISTER:
            return self.register(data, mac, address, now)
        console = self.consoles.get(mac)
        if console is None or console[0] != address or now - console[2] >= ONLINE_SECONDS:
            return
        past, console[5] = now - console[5], now
        console[3] = min(2 * self.RATE, console[3] + past * self.RATE) - 1
        console[4] = min(2 * self.BROADCAST_RATE, console[4] + past * self.BROADCAST_RATE)
        if console[3] < 0:
            console[3] = 0
            return
        target = data[12:18]
        peer = self.consoles.get(target)
        if peer is not None and (peer is console or now - peer[2] >= ONLINE_SECONDS):
            return
        if kind == self.PUNCH_REQUEST and len(data) == 18 and peer:
            for about, info, to in ((mac, address, peer[0]), (target, peer[0], address)):
                self.send(self.HEAD.pack(self.MAGIC, 1, self.PUNCH_PEER, about) + socket.inet_aton(info[0])
                          + struct.pack(">H", info[1]), to)
        elif kind == self.DATA and data[18:22] == self.FRAME_MAGIC and len(data) >= 18 + 60:
            if peer:
                self.send(data, peer[0])
            elif target == self.EVERYONE and data[18 + 5] == self.BROADCAST_KIND and console[4] >= 1:
                console[4] -= 1
                for other in self.consoles.values():
                    if other is not console and now - other[2] < ONLINE_SECONDS:
                        self.send(data, other[0])

    def register(self, data, mac, address, now):
        if len(data) < 30 or mac[0] & 1 or not any(mac):
            return
        size = struct.unpack_from(">H", data, 28)[0]
        if len(data) != 30 + size or size > 128:
            return
        xuid = f"{struct.unpack_from('>Q', data, 12)[0]:016X}"
        with self.live.lock:
            if not self.live.ticket_good(xuid, data[30:].decode("latin-1")):
                return
            name = self.live.accounts[xuid]["gamertag"]
        old = self.consoles.get(mac)
        if old and now - old[2] < ONLINE_SECONDS and old[1] != xuid and old[0] != address:
            return      # another player's console: its address is not given away
        if old is None:
            self.consoles = {m: c for m, c in self.consoles.items() if now - c[2] < ONLINE_SECONDS}
            if sum(c[1] == xuid for c in self.consoles.values()) >= 8:
                return
            log(name, "is on the relay")
        self.consoles[mac] = [address, xuid, now, *(old[3:] if old else (self.RATE, self.BROADCAST_RATE, now))]
        self.send(struct.pack(">IBB4sH", self.MAGIC, 1, self.REGISTER_ACK, socket.inet_aton(address[0]), address[1])
                  + data[20:28], address)


def start(host, port, relay_port, path, cert=None, key=None, verbose=False):
    live = Live(path)
    relay = Relay((host, relay_port), live)
    server = Server((host, port), live, relay, verbose)
    if cert:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        # the handshake on the connection's own thread, not where new ones are taken
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
    for run in (relay.run, server.serve_forever):
        threading.Thread(target=run, daemon=True).start()
    return server


def main():
    a = argparse.ArgumentParser(description="A SlopBox Live server for halo3-xbox (see README.md)")
    a.add_argument("--host", default="0.0.0.0", help="the address to listen on (all)")
    a.add_argument("--port", type=int, default=4000, help="HTTP, TCP (4000)")
    a.add_argument("--relay-port", type=int, default=3075, help="relay, UDP (3075, where the game looks)")
    a.add_argument("--data", default="slopbox_accounts.json", help="where the accounts are kept")
    a.add_argument("--cert", help="a certificate chain (PEM), for https://")
    a.add_argument("--key", help="its private key (PEM)")
    a.add_argument("--verbose", action="store_true", help="log every request")
    o = a.parse_args()
    server = start(o.host, o.port, o.relay_port, o.data, o.cert, o.key, o.verbose)
    log(f"listening: {'https' if o.cert else 'http'} on TCP {o.port}, relay on UDP {o.relay_port}, "
        f"{len(server.live.accounts)} accounts")
    try:
        while True:
            time.sleep(15)
            with server.live.lock:
                server.live.tidy()
    except KeyboardInterrupt:
        log("stopped")


if __name__ == "__main__":
    main()
