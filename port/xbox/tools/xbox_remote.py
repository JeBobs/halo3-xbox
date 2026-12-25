#!/usr/bin/env python3
"""
Host CLI for the halo3-xbox RXDK RemoteControl TCP server (port 1001).

Usage:
  python port/xbox/tools/xbox_remote.py <xbox-ip> ping
  python port/xbox/tools/xbox_remote.py <xbox-ip> status
  python port/xbox/tools/xbox_remote.py <xbox-ip> logs [--out halo3_tail.log]
  python port/xbox/tools/xbox_remote.py <xbox-ip> shot out.bmp
  python port/xbox/tools/xbox_remote.py <xbox-ip> exit      (starts the launcher)
  python port/xbox/tools/xbox_remote.py <xbox-ip> reboot    (to the dashboard)
"""
import argparse
import socket
import sys
from pathlib import Path


def recv_line(sock: socket.socket) -> str:
    data = bytearray()
    while True:
        ch = sock.recv(1)
        if not ch:
            break
        if ch == b"\r":
            continue
        if ch == b"\n":
            break
        data.extend(ch)
    return data.decode("utf-8", errors="replace")


def recv_exact(sock: socket.socket, count: int) -> bytes:
    buf = bytearray()
    while len(buf) < count:
        chunk = sock.recv(min(65536, count - len(buf)))
        if not chunk:
            break
        buf.extend(chunk)
    return bytes(buf)


def send_cmd(host: str, port: int, cmd: str, timeout: float = 10.0) -> tuple[str, bytes]:
    with socket.create_connection((host, port), timeout=timeout) as s:
        s.settimeout(timeout)
        s.sendall((cmd + "\r\n").encode("ascii"))
        header = recv_line(s)
        parts = header.split()
        if len(parts) >= 3 and parts[0] == "200" and parts[1] in ("LOGS", "BMP"):
            length = int(parts[2])
            return header, recv_exact(s, length)
        return header, b""


def main() -> int:
    ap = argparse.ArgumentParser(description="halo3-xbox RXDK RemoteControl client (TCP port 1001)")
    ap.add_argument("host", help="Xbox IPv4 address or hostname")
    ap.add_argument("command", choices=["ping", "status", "logs", "shot", "exit", "reboot"])
    ap.add_argument("output", nargs="?", help="Output file path for shot/logs")
    ap.add_argument("--port", type=int, default=1001)
    ap.add_argument("--full", action="store_true", help="shot: at full size, in strips from one frame after another")
    args = ap.parse_args()

    cmd = args.command.upper()
    header, payload = send_cmd(args.host, args.port, cmd + " FULL" * (cmd == "SHOT" and args.full))
    print(header)

    if cmd == "LOGS":
        text = payload.decode("utf-8", errors="replace")
        if args.output:
            Path(args.output).write_text(text, encoding="utf-8")
            print(f"Wrote {len(payload)} bytes to {args.output}")
        else:
            sys.stdout.write(text)
    elif cmd == "SHOT":
        out = Path(args.output or "shot.bmp")
        out.write_bytes(payload)
        print(f"Wrote {len(payload)} bytes to {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
