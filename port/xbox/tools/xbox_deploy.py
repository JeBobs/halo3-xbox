#!/usr/bin/env python3
"""
Build halo3-xbox and put it on a console running the Sunder launcher, then start it.

  python port/xbox/tools/xbox_deploy.py                     build, upload default.xbe + halo3.map, launch
  python port/xbox/tools/xbox_deploy.py --no-build          upload what is already built
  python port/xbox/tools/xbox_deploy.py --map riverworld.map   also upload a converted map to maps/ (repeatable)

The launcher hosts the FTP server, so a running game is told to EXIT first. Settings: xbox_deploy.env in the
repository's root (copy xbox_deploy.env.example).
"""
import argparse
import ftplib
import os
import subprocess
import sys
import time
from pathlib import Path

from xbox_remote import send_cmd

REPO = Path(os.path.abspath(__file__)).parents[3]  # not resolve(): a mapped drive must not become its UNC path
BUILD = REPO / "build-xbox-rxdk"


def load_env(path: Path) -> dict:
    env = {"FTP_PORT": "21", "REMOTE_PORT": "1001", "GAME_XBE": ""}
    if not path.is_file():
        raise SystemExit(f"ERROR: no {path}: copy xbox_deploy.env.example and edit it")
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        key, equals, value = line.strip().partition("=")
        if equals and not key.startswith("#"):
            env[key.strip()] = value.strip().replace('"', "")
    missing = [k for k in ("FTP_HOST", "FTP_USER", "FTP_PASS", "REMOTE_DIR") if not env.get(k)]
    if missing:
        raise SystemExit(f"ERROR: {path} does not set {', '.join(missing)}")
    return env


def ask(env: dict, command: str) -> str:
    """The console's one-line reply, or "" when nothing answers."""
    try:
        return send_cmd(env["FTP_HOST"], int(env["REMOTE_PORT"]), command, timeout=3.0)[0]
    except OSError:
        return ""


def role(env: dict) -> str:
    reply = ask(env, "PING")
    if "LAUNCHER" in reply:
        return "launcher"
    # PONG: halo3-xbox builds from before EXIT started the launcher
    return "game" if "GAME" in reply or "PONG" in reply else ""


def wait_role(env: dict, want: str, seconds: float) -> bool:
    deadline = time.monotonic() + seconds
    while role(env) != want:
        if time.monotonic() > deadline:
            return False
        time.sleep(1)
    return True


def to_launcher(env: dict, seconds: float) -> None:
    now = role(env)
    if now == "game":
        print("[deploy] a game is running: EXIT")
        ask(env, "EXIT")
    elif not now:
        print(f"[deploy] nothing answers at {env['FTP_HOST']}:{env['REMOTE_PORT']}; waiting for the launcher")
    if not wait_role(env, "launcher", seconds):
        raise SystemExit("ERROR: the launcher did not come up. Start it on the console and run this again "
                         "(builds from before the launcher exit go to the dashboard instead).")
    print("[deploy] launcher is up")


def upload(env: dict, files: list) -> None:
    root = "/" + env["REMOTE_DIR"].strip("/")
    root = "" if root == "/" else root
    with ftplib.FTP() as ftp:
        ftp.connect(env["FTP_HOST"], int(env["FTP_PORT"]), timeout=60)
        ftp.login(env["FTP_USER"], env["FTP_PASS"])
        ftp.voidcmd("TYPE I")
        for local, remote in files:
            remote, size, start = f"{root}/{remote}", local.stat().st_size, time.monotonic()
            folder = remote.rpartition("/")[0]
            if folder:
                try:
                    ftp.mkd(folder)
                except ftplib.error_perm:
                    pass  # already there; if it could not be made, the upload says so
            with local.open("rb") as source:
                ftp.storbinary(f"STOR {remote}", source, 65536)
            # the launcher's server reports success on a full disk: only the size tells
            stored = ftp.size(remote)
            if stored != size:
                raise SystemExit(f"ERROR: {remote} is {stored} bytes on the console, not {size}: is its disk full?")
            print(f"[deploy] {remote}: {size:,} bytes in {time.monotonic() - start:.1f} s")


def launch(env: dict, seconds: float) -> None:
    reply = ask(env, f"LAUNCH {env['GAME_XBE']}".strip())
    print(f"[deploy] LAUNCH: {reply or 'no reply'}")
    if reply.startswith("ERR"):
        raise SystemExit("ERROR: uploaded, but the launcher would not start it: it lists only XBEs in its ftp_root "
                         "or one folder below (see GAME_XBE in xbox_deploy.env.example)")
    if not wait_role(env, "game", seconds):
        raise SystemExit("ERROR: uploaded and launched, but the game does not answer yet")
    print("[deploy] the game is up")


def build() -> None:
    link = [sys.executable, REPO / "port/xbox/build/link-xbox-rxdk.py", "--build-dir", BUILD,
            "--retail", REPO / "local/reference/default.pe", "--force-multiple"]
    for command, folder in ((["ninja"], BUILD), (link, REPO)):
        if subprocess.run([str(c) for c in command], cwd=folder).returncode:
            raise SystemExit("ERROR: the build failed; nothing was uploaded")


def main() -> int:
    ap = argparse.ArgumentParser(description="Build, upload and start halo3-xbox through the Sunder launcher")
    ap.add_argument("--no-build", action="store_true", help="upload what is already built")
    ap.add_argument("--no-launch", action="store_true", help="leave the console in the launcher")
    ap.add_argument("--map", type=Path, action="append", default=[], help="a converted map, or its .h3s or .h3c, to put in maps/ as well")
    ap.add_argument("--env", type=Path, default=REPO / "xbox_deploy.env")
    ap.add_argument("--timeout", type=float, default=90, help="seconds to wait for the launcher and the game")
    args = ap.parse_args()

    env = load_env(args.env)
    if not args.no_build:
        build()
    files = [(BUILD / "xbe/default.xbe", "default.xbe"), (BUILD / "xbe/link/halo3.map", "halo3.map")]
    files += [(m, f"maps/{m.name}") for m in args.map]
    for local, _ in files:
        if not local.is_file():
            raise SystemExit(f"ERROR: no {local}")
    to_launcher(env, args.timeout)
    upload(env, files)
    if not args.no_launch:
        launch(env, args.timeout)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
