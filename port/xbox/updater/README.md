# The Halo 3 updater

A program for the console that installs the game, keeps it up to date, repairs it and sends us its log; the service it talks to;
and `Deploy.cmd`, which puts a new build out in one step.

| | |
|---|---|
| `app/` | the console's program. `update.cpp` is the whole engine and also runs on the PC (`update_test.cpp`); `launcher/` is NXLauncher's menu code |
| `service/updates.py` | publishes builds and serves them, takes logs in and posts them on Wave. One file, Python's own library only |
| `service/compose.yml` | the same in Docker |
| `deploy.py`, `Deploy.cmd` | compile, try, publish, upload, announce |

## How it works

A build is cut into 4 KB blocks. The console compares the blocks it has with the new build's list and fetches only those it has
nowhere in the old file: from one build to the next a few MB instead of 2.4 GB. Every block's hash is checked before it is written,
and the list of files is signed, so plain http and any server or cache in between are safe. An update that is broken off, even by
the power switch, goes on where it stopped. `halo3-xbox.txt` (the settings) stays as the player has it.

A 128 MB console may choose either version; a 64 MB console only the 64 MB one.

## The server (Alpine)

```sh
apk add docker docker-cli-compose openssh && rc-update add docker && service docker start
mkdir -p /srv/halo3/data/logs && cd /srv/halo3
# here: Dockerfile, .dockerignore, compose.yml, updates.py and .env (from .env.example)
docker compose up -d --build
docker compose logs -f          # "serving /data on port 8360: builds 128, 64"
wget -qO- http://127.0.0.1:8360/health
```

In the server's `.env`:

* `UPDATES_USER`: the numbers `id -u` and `id -g` print for the account that uploads. It must own `data`, or no log can be stored.
* `UPDATES_BIND=0.0.0.0` if consoles reach the port directly; `127.0.0.1` behind a reverse proxy, with `UPDATES_BEHIND_PROXY=1`.
* The console speaks **http only**: a proxy must not send it on to https.
* `UPDATES_TOKEN`: only updaters that carry it are served. The builds hold the game's own data, so do not leave this empty on a public address.
* `WAVE_BOT_TOKEN`, `WAVE_LOG_CHANNEL`: where logs are posted. A log can hold a gamertag and network addresses: use a channel only the team can read.

The signing key never goes to the server.

## The server (Windows)

Docker Desktop with WSL 2 (Windows 11, or Windows 10 22H2), "Start Docker Desktop when you sign in" on. Copy the folder `service`
without `keys` to that computer, and in PowerShell there:

```powershell
docker compose up -d --build
curl.exe http://127.0.0.1:8360/health
# as administrator, once
New-NetFirewallRule -DisplayName "Halo 3 updates" -Direction Inbound -Protocol TCP -LocalPort 8360 -Action Allow
```

In its `.env`: `UPDATES_BIND=0.0.0.0`, `UPDATES_LOG_HOUR=300` (all players have one address behind Docker Desktop), `UPDATES_USER` as it is.
Without Docker the same service runs with Python alone: `python updates.py serve --env .env`.

`UPDATES_REMOTE` (ssh) wants a Unix server. For a Windows one, share its `data` folder with the computer that builds and set
`UPDATES_DATA=//SERVER/halo3-data` there; `Deploy.cmd` then writes into it.

## The computer that builds

`service/.env` there: `BUILD_64`, `BUILD_128`, `UPDATES_REMOTE=user@host:/srv/halo3/data` (ssh with a key, no password),
`UPDATES_URL` (the address consoles use), the same `UPDATES_TOKEN`, and the Wave channels.

* **`Deploy.cmd`**: a new build, from the source to the players.
* `python deploy.py folders`: the build folders as they are.
* `python deploy.py updater`: the updater itself, with this address and key in it, as a zip on Wave. Needed once, and again if the address, the token or the key changes.

**`service/keys/updates.key` signs every build. Keep a copy somewhere safe:** without it nobody's updater accepts another build, and
whoever has it can put programs on the players' consoles.

## Checks

```
python service/updates.py test
python app/build.py --pc
python service/check.py <build-xbox-rxdk/updater/pc/update_test.exe>     # installs, updates, 60 kills, damage, wrong keys
```
