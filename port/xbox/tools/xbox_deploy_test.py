#!/usr/bin/env python3
"""Runs xbox_deploy.py against a fake console on this machine: the remote port in its two roles and the launcher's
FTP server, which reports success whatever it stored. Uploads nothing anywhere else."""
import contextlib
import io
import socketserver
import sys
import tempfile
import threading
from pathlib import Path

import xbox_deploy


class Console:
    def __init__(self, role="game", full_disk=False, listed=True):
        self.role, self.full_disk, self.listed = role, full_disk, listed
        self.commands, self.files = [], {}


def serve(handler, console):
    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), handler)
    server.daemon_threads, server.console = True, console
    threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True).start()
    return server


class Remote(socketserver.StreamRequestHandler):
    def handle(self):
        console, line = self.server.console, self.rfile.readline().decode().strip()
        console.commands.append(line)
        reply = f"OK {console.role.upper()}"
        if line == "EXIT":
            console.role, reply = "launcher", "OK EXITING"
        elif line.startswith("LAUNCH"):
            if console.listed:
                console.role, reply = "game", "OK LAUNCHING"
            else:
                reply = "ERR no xbe matches"
        self.wfile.write(f"{reply}\r\n".encode())


class Ftp(socketserver.StreamRequestHandler):
    def handle(self):
        console, data = self.server.console, None
        say = lambda text: self.wfile.write(f"{text}\r\n".encode())
        say("220 ready")
        for raw in self.rfile:
            verb, _, arg = raw.decode().rstrip("\r\n").partition(" ")
            if console.role != "launcher":
                say("421 no FTP while a game runs")
                return
            if verb == "USER":
                say("331 password")
            elif verb == "PASS":
                say("230 in" if arg == "secret" else "530 no")
            elif verb == "PASV":
                data = socketserver.TCPServer(("127.0.0.1", 0), None)
                port = data.server_address[1]
                say(f"227 Entering Passive Mode (127,0,0,1,{port >> 8},{port & 255}).")
            elif verb == "STOR":
                say("150 go")
                with data.socket.accept()[0] as sock, sock.makefile("rb") as source:
                    body = source.read()
                data.server_close()
                console.files[arg] = body[:10] if console.full_disk else body
                say("226 Transfer status.")
            elif verb == "SIZE":
                say(f"213 {len(console.files[arg])}")
            elif verb == "MKD":
                say("550 Directory created.")
            elif verb == "QUIT":
                say("221 bye")
                return
            else:
                say("200 ok")


def run(console, *extra):
    with tempfile.TemporaryDirectory() as folder, serve(Remote, console) as remote, serve(Ftp, console) as ftp:
        root = Path(folder)
        (root / "xbe/link").mkdir(parents=True)
        (root / "xbe/default.xbe").write_bytes(b"XBEH" * 50000)
        (root / "xbe/link/halo3.map").write_bytes(b"map")
        (root / "level.map").write_bytes(b"level" * 10)
        (root / "env").write_text(f"# comment\nFTP_HOST=127.0.0.1\nFTP_USER=xbox\nFTP_PASS=secret\n"
                                  f"FTP_PORT={ftp.server_address[1]}\nREMOTE_PORT={remote.server_address[1]}\n"
                                  "REMOTE_DIR=/Halo 3/\nGAME_XBE=F:\\Games\\Halo 3\\default.xbe\n")
        xbox_deploy.BUILD = root
        sys.argv = ["xbox_deploy.py", "--no-build", "--env", str(root / "env"), "--timeout", "2", *extra,
                    "--map", str(root / "level.map")]
        error = ""
        with contextlib.redirect_stdout(io.StringIO()):
            try:
                xbox_deploy.main()
            except SystemExit as stop:
                error = str(stop)
        remote.shutdown()
        ftp.shutdown()
        return error


good = Console()
assert run(good) == ""
assert "EXIT" in good.commands and "LAUNCH F:\\Games\\Halo 3\\default.xbe" in good.commands, good.commands
assert {k: len(v) for k, v in good.files.items()} == {
    "/Halo 3/default.xbe": 200000, "/Halo 3/halo3.map": 3, "/Halo 3/maps/level.map": 50}

idle = Console("launcher")
assert run(idle, "--no-launch") == "" and len(idle.files) == 3
assert not {"EXIT"} & set(idle.commands) and not any(c.startswith("LAUNCH") for c in idle.commands)

full = Console("launcher", full_disk=True)
assert "disk full" in run(full) and full.role == "launcher", "a short upload must stop before LAUNCH"
assert "would not start" in run(Console("launcher", listed=False))
print("xbox_deploy: ok")
