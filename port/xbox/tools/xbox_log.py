#!/usr/bin/env python3
"""UDP log receiver for halo3-xbox (zero external dependencies).

Listens for log datagrams sent by port/xbox/src/nx_kernel.c (default UDP 9999)
from xemu (10.0.2.2:9999) or a real Xbox (broadcast or HALO3_XBOX_LOG_HOST).

Optionally appends all output to a file (--out) and live-symbolicates
00xxxxxx XBE code addresses against halo3.map (--map).

Examples:
    python port/xbox/tools/xbox_log.py
    python port/xbox/tools/xbox_log.py --out halo3_run.log --map build-xbox/xbe/link/halo3.map
"""

from __future__ import annotations

import argparse
import bisect
import datetime
import re
import socket
import sys
from typing import List, Optional, Tuple

ADDR_RE = re.compile(r"\b(00[0-9a-fA-F]{6})\b")
# MSVC / lld-link map row format:
#  0001:00001234       _foo_bar   00011234 f   obj.o
MAP_LINE_RE = re.compile(
    r"^\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{8})\b"
)


class MapSymbolizer:
    """Binary-search symbol lookup loaded from an lld-link/MSVC .map file."""

    def __init__(self, map_path: str) -> None:
        entries: List[Tuple[int, str]] = []
        with open(map_path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                m = MAP_LINE_RE.match(line)
                if not m:
                    continue
                name, addr_hex = m.group(1), m.group(2)
                addr = int(addr_hex, 16)
                if addr >= 0x00010000:
                    entries.append((addr, name))
        entries.sort(key=lambda item: item[0])
        self._addrs = [e[0] for e in entries]
        self._names = [e[1] for e in entries]

    def __len__(self) -> int:
        return len(self._addrs)

    def lookup(self, addr: int) -> Optional[str]:
        if not self._addrs:
            return None
        idx = bisect.bisect_right(self._addrs, addr) - 1
        if idx < 0:
            return None
        sym_addr = self._addrs[idx]
        offset = addr - sym_addr
        # Skip wildly distant matches (likely non-code hex values).
        if offset > 0x40000:
            return None
        return f"{self._names[idx]}+0x{offset:x}"

    def annotate(self, line: str) -> str:
        def repl(match: re.Match[str]) -> str:
            raw = match.group(1)
            addr = int(raw, 16)
            if addr < 0x00010000 or addr > 0x00FFFFFF:
                return raw
            sym = self.lookup(addr)
            return f"{raw} ({sym})" if sym else raw

        return ADDR_RE.sub(repl, line)


def parse_args(argv: Optional[List[str]] = None) -> argparse.Namespace:
    p = argparse.ArgumentParser(description="Receive UDP logs from halo3-xbox")
    p.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    p.add_argument("--port", type=int, default=9999, help="UDP port (default: 9999)")
    p.add_argument("--out", default="", help="Append formatted output to this log file")
    p.add_argument("--map", dest="map_file", default="", help="Optional halo3.map for live symbolication")
    p.add_argument("--no-timestamp", action="store_true", help="Omit host timestamps")
    return p.parse_args(argv)


def main(argv: Optional[List[str]] = None) -> int:
    args = parse_args(argv)
    symbolizer: Optional[MapSymbolizer] = None
    if args.map_file:
        symbolizer = MapSymbolizer(args.map_file)
        print(
            f"[xbox_log] loaded {len(symbolizer)} symbols from {args.map_file}",
            file=sys.stderr,
            flush=True,
        )

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.bind((args.host, args.port))
    print(
        f"[xbox_log] listening on udp://{args.host}:{args.port}",
        file=sys.stderr,
        flush=True,
    )

    out_file = open(args.out, "a", encoding="utf-8", errors="replace") if args.out else None
    carry = ""
    try:
        while True:
            data, addr = sock.recvfrom(65535)
            text = data.decode("utf-8", errors="replace").replace("\r\n", "\n")
            carry += text
            lines = carry.split("\n")
            carry = lines.pop()
            stamp = ""
            if not args.no_timestamp:
                now = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
                stamp = f"[{now} {addr[0]}] "
            for line in lines:
                if symbolizer is not None:
                    line = symbolizer.annotate(line)
                formatted = f"{stamp}{line}\n"
                sys.stdout.write(formatted)
                sys.stdout.flush()
                if out_file is not None:
                    out_file.write(formatted)
                    out_file.flush()
    except KeyboardInterrupt:
        if carry:
            line = symbolizer.annotate(carry) if symbolizer is not None else carry
            sys.stdout.write(f"{line}\n")
            sys.stdout.flush()
            if out_file is not None:
                out_file.write(f"{line}\n")
                out_file.flush()
        print("\n[xbox_log] stopped", file=sys.stderr, flush=True)
    finally:
        sock.close()
        if out_file is not None:
            out_file.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
