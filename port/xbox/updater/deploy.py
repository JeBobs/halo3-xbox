"""A new build to the players, in one step (Deploy.cmd: with a click). Settings: service/.env (see .env.example).

  python deploy.py              compiles the game, tries it (DEPLOY_CHECK), puts it into the folders BUILD_64 and BUILD_128,
                                publishes both, uploads what the server lacks (UPDATES_REMOTE) and announces it on Wave
  python deploy.py folders      the same with the folders as they are: nothing compiled
  python deploy.py updater      builds the updater with this service's address and key and posts it on Wave
  --name <text>                 the build's name, else the date and the commit     --quiet   nothing on Wave

It stops at the first thing that fails; until the last step of the upload the players still get the build before."""
import argparse, filecmp, io, os, re, shlex, shutil, subprocess, sys, tarfile, time, zipfile
from pathlib import Path
HERE = Path(__file__).resolve().parent; REPO = HERE.parents[2]; SERVICE = HERE / "service"
sys.path.insert(0, str(SERVICE))
import updates


def settings():
    file = SERVICE / ".env"
    if not file.exists():
        sys.exit(f"copy {SERVICE / '.env.example'} to .env and fill it in")
    updates.settings(file)


def place(name, default=""):
    value = os.environ.get(name) or default
    return (SERVICE / value).resolve() if value else None


def step(text):
    print(f"\n== {text}", flush=True)


def git(*args):
    return subprocess.run(["git", "-c", "safe.directory=*", *args], cwd=REPO, capture_output=True, text=True, encoding="utf8").stdout.strip()


def compile_game():
    step("compiling the game")
    build = REPO / "build-xbox-rxdk"
    subprocess.run(["ninja"], cwd=build, check=True, stdout=subprocess.DEVNULL)
    subprocess.run([sys.executable, str(REPO / "port/xbox/build/link-xbox-rxdk.py"), "--retail", "local/reference/default.pe", "--force-multiple"], cwd=REPO, check=True, stdout=subprocess.DEVNULL)
    program = build / "xbe/default.xbe"
    if program.stat().st_mtime < time.time() - 600:
        sys.exit("the program was not linked anew")
    if os.environ.get("DEPLOY_CHECK"):
        step("trying it")
        if subprocess.run(os.environ["DEPLOY_CHECK"].replace("{program}", str(program)), shell=True).returncode:
            sys.exit("the program is not fit to go out: nothing was changed")
    for folder in (place("BUILD_64"), place("BUILD_128")):
        for source, name in ((program, "default.xbe"), (build / "xbe/link/halo3.map", "halo3.map")):
            if folder:
                shutil.copyfile(source, folder / (name + ".tmp"))
                if not filecmp.cmp(source, folder / (name + ".tmp"), shallow=False):
                    sys.exit(f"{folder / name}: the copy differs")
                os.replace(folder / (name + ".tmp"), folder / name)


def upload(data):
    """What the server's store lacks, over ssh: contents, then indexes, then the manifests, which make it the build."""
    remote = os.environ.get("UPDATES_REMOTE")
    if not remote:
        return print("UPDATES_REMOTE is not set: the service uses this computer's store")
    host, _, path = remote.partition(":")
    if not re.fullmatch(r"[\w.@-]+", host) or host.startswith("-") or not path:
        sys.exit("UPDATES_REMOTE: user@host:/path/to/data")
    there = shlex.quote(path)
    step(f"uploading to {host}")
    r = subprocess.run(["ssh", host, f"mkdir -p {there}/m {there}/i {there}/o {there}/p {there}/logs && cd {there} && find i o p -type f -exec stat -c '%s %n' {{}} +"], stdout=subprocess.PIPE, text=True)
    if r.returncode:
        sys.exit("the server does not answer")
    has = {n: int(s) for s, n in (l.split(" ", 1) for l in r.stdout.splitlines())}
    used = sorted({i for f in (data / "m").iterdir() if "." not in f.name for i in re.findall(r"^file (\w{40}) ", f.read_text(), re.M)})
    for kinds in ("op", "i"):
        lacks = [f for f in (data / k / i for k in kinds for i in used) if has.get(f"{f.parent.name}/{f.name}") != f.stat().st_size]
        size, done, last = sum(f.stat().st_size for f in lacks), 0, 0
        if not lacks:
            continue
        print(f"{len(lacks)} files, {size / 2**20:.0f} MB", flush=True)
        p = subprocess.Popen(["ssh", host, f"cd {there} && tar xf -"], stdin=subprocess.PIPE)
        with tarfile.open(fileobj=p.stdin, mode="w|", bufsize=1 << 20) as t:
            for f in lacks:
                t.add(f, f"{f.parent.name}/{f.name}", filter=lambda i: (setattr(i, "mode", 0o644), setattr(i, "mtime", int(time.time())), i)[2])
                done += f.stat().st_size
                if time.time() - last > 5:
                    print(f"  {done * 100 // size}%", flush=True); last = time.time()
        p.stdin.close()
        if p.wait():
            sys.exit("the upload broke off; start again to go on")
    text = io.BytesIO()
    with tarfile.open(fileobj=text, mode="w") as t:
        for f in (data / "m").iterdir():
            i = tarfile.TarInfo(f"m/.{f.name}.tmp"); i.size, i.mode, i.mtime = f.stat().st_size, 0o644, int(time.time())
            t.addfile(i, open(f, "rb"))
    moves = " && ".join(f"mv m/.{f.name}.tmp m/{f.name}" for f in sorted((data / "m").iterdir(), reverse=True))
    if subprocess.run(["ssh", host, f"cd {there} && tar xf - && {moves}"], input=text.getvalue()).returncode:
        sys.exit("the manifests did not arrive; start again")


def tell(channel, text, name=None, body=b""):
    if channel and os.environ.get("WAVE_BOT_TOKEN"):
        step(f"telling Wave ({channel})")
        wave = updates.Wave()
        wave.send(wave.channel(channel), text, name, body)


def deploy(name, compiled, quiet):
    data, keys = place("UPDATES_DATA", "./data"), place("UPDATES_KEYS", "./keys")
    commit = git("rev-parse", "--short", "HEAD")
    name = name or time.strftime("%Y-%m-%d ") + commit
    if compiled:
        compile_game()
    for build in ("64", "128"):
        folder = place(f"BUILD_{build}")
        if folder:
            step(f"publishing {folder}")
            updates.publish(data, keys, build, folder, name)
    upload(data)
    mark = data / "deployed"
    was = mark.read_text().strip() if mark.exists() else ""
    news = git("log", "--no-merges", "--format=%s", f"{was}..HEAD").splitlines() if re.fullmatch(r"[0-9a-f]{4,40}", was) else []
    mark.write_text(commit)
    if not quiet:
        tell(os.environ.get("WAVE_NEWS_CHANNEL"), f"**Build {name} is out.** Start the Halo 3 Updater on your console to get it.\n"
            + "\n".join("- " + re.sub(r"^[\w ]+: ", "", n) for n in news[:25]))
    print(f"\nbuild {name} is out")


def updater(quiet):
    url = os.environ.get("UPDATES_URL", "")
    if not url.startswith("http://") or "example.org" in url:
        sys.exit("UPDATES_URL in service/.env: the service's address, http://...")
    step("building the updater")
    out = REPO / "build-xbox-rxdk/updater"
    subprocess.run([sys.executable, str(HERE / "app/build.py"), "server=" + url, "key=" + updates.public_key(place("UPDATES_KEYS", "./keys")), "token=" + os.environ.get("UPDATES_TOKEN", ""), "auto="], check=True)
    file = out / "Halo 3 Updater.zip"
    with zipfile.ZipFile(file, "w", zipfile.ZIP_DEFLATED) as z:
        for n in ("default.xbe", "update.txt"):
            z.write(out / n, "Halo 3 Updater/" + n)
    print(file)
    if not quiet:
        tell(os.environ.get("WAVE_UPDATER_CHANNEL"), "**Halo 3 Updater for the original Xbox.** Unpack it, copy the folder to the console (for example to E:\\Apps) and start it. "
            "It installs the game, keeps it up to date and can send us the game's log: tell us the code it shows.", file.name.replace(" ", "-"), file.read_bytes())


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("what", nargs="?", choices=("game", "folders", "updater"), default="game")
    p.add_argument("--name", default="")
    p.add_argument("--quiet", action="store_true")
    a = p.parse_args()
    settings()
    updater(a.quiet) if a.what == "updater" else deploy(a.name, a.what == "game", a.quiet)
