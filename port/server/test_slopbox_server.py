#!/usr/bin/env python3
"""Plays two consoles (and a stranger) through slopbox_server.py on this machine: python test_slopbox_server.py"""
import base64
import http.client
import json
import os
import socket
import struct
import tempfile

import slopbox_server as sb

HEAD = struct.Struct(">IBB6s")
S = f"/xlive/v1/titles/{sb.TITLE}/sessions"


class Console:
    def __init__(self, server, n):
        self.server, self.mac, self.token = server, bytes([2, 0, 0, 0, 0, n]), None
        self.machine = "FA00" + self.mac.hex().upper()
        self.http = http.client.HTTPConnection(*server.server_address, timeout=5)
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind(("127.0.0.1", 0))
        self.udp.settimeout(0.3)
        self.relay = server.relay.socket.getsockname()

    def call(self, method, path, body=None, token=None):
        token = token or self.token
        self.http.request(method, path, None if body is None else json.dumps(body),
                          {"Authorization": "Bearer " + token} if token else {})
        r = self.http.getresponse()
        return r.status, json.loads(r.read())

    def sign_up(self, name):
        status, a = self.call("POST", "/xlive/v1/accounts", {"gamertag": name})
        assert status == 201, a
        self.xuid, self.token = a["xuid"], a["token"]
        return self.beat(newInstance=True)

    def beat(self, **more):
        return self.call("POST", "/xlive/v1/players", {"xuid": self.xuid, "gamertag": "x", "machineId": self.machine, **more})

    def head(self, kind):
        return HEAD.pack(sb.Relay.MAGIC, 1, kind, self.mac)

    def register(self, ticket, xuid=None):
        self.send(self.head(1) + struct.pack(">Q", int(xuid or self.xuid, 16)) + b"nonce123" + struct.pack(">H", len(ticket))
                  + ticket.encode())
        return self.receive()

    def frame(self, to, kind=1):
        inner = b"H3SL" + bytes([1, kind]) + bytes(20) + self.mac + bytes(28) + b"hello"
        return self.head(7) + to + inner

    def send(self, data):
        self.udp.sendto(data, self.relay)

    def receive(self):
        try:
            return self.udp.recv(2048)
        except TimeoutError:
            return None


def main():
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "accounts.json")
        server = sb.start("127.0.0.1", 0, 0, path)
        a, b, c = (Console(server, n) for n in (1, 2, 3))

        # accounts
        assert a.sign_up("Chief 117")[0] == 200 and b.sign_up("Arbiter")[0] == 200
        assert c.call("POST", "/xlive/v1/accounts", {"gamertag": "chief117"})[0] == 409
        for bad in ("", " x", "x" * 16, "a\nb", "a/b", 5, None):
            assert c.call("POST", "/xlive/v1/accounts", {"gamertag": bad})[0] == 400, bad
        assert c.call("POST", "/xlive/v1/accounts", {"gamertag": "New"}, "wrong")[0] == 401
        assert a.call("POST", "/xlive/v1/accounts", {"gamertag": "Chief 117"})[1]["xuid"] == a.xuid
        with open(path) as f:
            assert a.token not in f.read(), "a token is kept readable"
        again = sb.Live(path)
        assert again.by_token[again.digest(a.token)] == a.xuid and again.ticket_mark(a.xuid, 1) == server.live.ticket_mark(a.xuid, 1)

        # heartbeats: for oneself, and for guests of a player on the same console
        assert a.call("POST", "/xlive/v1/players", {"xuid": b.xuid, "machineId": a.machine})[0] == 403
        guest = f"{int(a.xuid, 16) | 1 << 54:016X}"
        assert c.call("POST", "/xlive/v1/players", {"xuid": guest, "machineId": a.machine})[0] == 200
        assert c.call("POST", "/xlive/v1/players", {"xuid": guest, "machineId": b.machine})[0] == 401
        assert c.call("POST", "/xlive/v1/players", {"xuid": a.xuid, "machineId": a.machine})[0] == 401

        # a session: hosted, found, joined until full, arbitrated, migrated, deleted
        sid, addr, key = "09" * 8, base64.b64encode(bytes(36)).decode(), base64.b64encode(bytes(16)).decode()
        new = {"sessionId": sid, "flags": 0x2F, "xnaddr": addr, "xnkey": key, "publicSlots": 1, "privateSlots": 1,
               "properties": [], "contexts": [{"id": "0000800b", "value": 3}]}
        find = {"procedureIndex": 0, "maxResults": 10, "numUsers": 1, "properties": [], "contexts": []}
        assert c.call("GET", f"{S}/{sid}")[0] == 401
        assert a.call("POST", S, {**new, "xnaddr": "AAAA"})[0] == 400
        assert a.call("POST", S, new)[0] == 201 and b.call("POST", S, new)[0] == 409
        assert [s["sessionId"] for s in b.call("POST", S + "/search", find)[1]["sessions"]] == [sid]
        assert not b.call("POST", S + "/search", {**find, "contexts": [{"id": "0000800B", "value": 4}]})[1]["sessions"]
        assert not a.call("POST", S + "/search", find)[1]["sessions"]
        a.call("POST", f"{S}/{sid}/modify", {"qosEnabled": False})
        assert not b.call("POST", S + "/search", find)[1]["sessions"]
        assert b.call("POST", f"{S}/{sid}/modify", {"qosEnabled": True})[0] == 403
        assert a.call("POST", f"{S}/{sid}/join", {"players": [{"xuid": a.xuid, "private": True}, {"xuid": b.xuid, "private": False}]})[0] == 200
        assert a.call("POST", f"{S}/{sid}/join", {"players": [{"xuid": guest, "private": False}]})[0] == 409
        assert b.call("GET", f"{S}/{sid}")[1]["openPublicSlots"] == 0
        machines = b.call("POST", f"{S}/{sid}/arbitration", {"nonce": "0" * 16})[1]
        assert machines["totalPlayers"] == 2 and {m["machineId"] for m in machines["machines"]} == {a.machine, b.machine}
        assert b.call("POST", f"{S}/{sid}/leave", {"xuids": [a.xuid]})[0] == 403
        assert b.call("POST", f"{S}/{sid}/migrate", {"xnaddr": addr, "xnkey": key})[0] == 200
        assert a.call("DELETE", f"{S}/{sid}")[0] == 403 and b.call("DELETE", f"{S}/{sid}")[0] == 200
        assert b.call("GET", f"{S}/{sid}")[0] == 404

        # friends and invites
        assert a.call("GET", "/xlive/v1/friends")[1]["friends"] == [{"xuid": b.xuid, "gamertag": "Arbiter", "online": True}]
        invite = {"to": [b.xuid], "sessionClass": 2, "session": {"sessionId": sid, "xnaddr": addr, "xnkey": key}}
        assert a.call("POST", "/xlive/v1/invites/send", invite)[0] == a.call("POST", "/xlive/v1/invites/send", invite)[0] == 200
        got = b.call("GET", "/xlive/v1/invites/poll")[1]["invites"]
        assert len(got) == 1 and got[0]["fromGamertag"] == "Chief 117"
        a.call("POST", "/xlive/v1/invites/ack", {"id": got[0]["id"], "accepted": True})      # not a's to answer
        assert b.call("GET", "/xlive/v1/invites/poll")[1]["invites"]
        b.call("POST", "/xlive/v1/invites/ack", {"id": got[0]["id"], "accepted": True})
        assert not b.call("GET", "/xlive/v1/invites/poll")[1]["invites"]

        # rubbish
        for method, where, body, status in (("POST", S, [], 400), ("GET", "/nothing", None, 404), ("GET", "/", None, 200),
                                            ("POST", f"{S}/{sid}/join", {"players": "x"}, 404)):
            assert a.call(method, where, body)[0] == status, where
        a.http.request("POST", S, headers={"Content-Length": str(1 << 30)})
        assert a.http.getresponse().status == 413
        a.http.close()      # (as the server does)

        # the relay
        ta, tb = (p.call("POST", "/xlive/v1/relay/ticket", {})[1]["ticket"] for p in (a, b))
        assert a.register("1" + ta) is None and a.register(tb) is None and a.register(ta, b.xuid) is None
        ack = a.register(ta)
        assert ack == struct.pack(">IBB", sb.Relay.MAGIC, 1, 2) + socket.inet_aton("127.0.0.1") \
            + struct.pack(">H", a.udp.getsockname()[1]) + b"nonce123"
        assert b.register(tb)
        a.send(a.frame(b.mac))
        assert b.receive() == a.frame(b.mac)
        a.send(a.frame(b"\xff" * 6, kind=3))                      # a search reaches the others, not its sender
        assert b.receive() == a.frame(b"\xff" * 6, kind=3) and a.receive() is None
        a.send(a.frame(b"\xff" * 6, kind=1))                      # nothing else goes to everyone
        c.send(a.frame(b.mac))                                    # a stranger in a's name
        c.send(c.frame(b.mac))
        a.send(a.head(7) + b.mac + bytes(80))                     # not a frame of the game's
        assert b.receive() is None
        for _ in range(3 * sb.Relay.BROADCAST_RATE):
            a.send(a.frame(b"\xff" * 6, kind=3))
        n = 0
        while b.receive():
            n += 1
        assert 0 < n < 3 * sb.Relay.BROADCAST_RATE, n
        a.send(a.head(3) + b.mac)                                 # introduced to each other
        for me, other in ((a, b), (b, a)):
            assert me.receive() == HEAD.pack(sb.Relay.MAGIC, 1, 4, other.mac) + socket.inet_aton("127.0.0.1") \
                + struct.pack(">H", other.udp.getsockname()[1])
        server.shutdown()
        server.server_close()
    print("ok")


if __name__ == "__main__":
    main()
