# A SlopBox Live server of your own

`slopbox_server.py` is what the game's Xbox Live stand-in (`port/sdk/online/live.c`, `lan.c`) talks to: accounts,
who is online, invites, and a relay that lets consoles play together across the Internet without any setting in the
players' routers. Python 3.9 or later; nothing to install.

    python slopbox_server.py

It listens on **TCP 4000** (HTTP) and **UDP 3075** (the relay), and keeps the accounts in `slopbox_accounts.json` in
the folder it was started in. `--help` lists the options. `python test_slopbox_server.py` checks it.

## Pointing the game at it

In `halo3-xbox.txt` beside `default.xbe`, with the address of the computer the server runs on:

    HALO3_LIVE_SERVER=http://203.0.113.7:4000

(The PC game: `--live http://203.0.113.7:4000`.) A name works as well as a number. Without the line the game uses
`https://slopboxlive.com`.

- **At home**, use the computer's address in the home network (`ipconfig` shows it). Windows asks once whether Python
  may take connections: allow it for private networks.
- **Friends elsewhere** need your public address, and your router has to send **TCP 4000 and UDP 3075** to that
  computer. That opens the server to the whole Internet: see "Who can get in". Your own console keeps using the home
  address. A small rented server does the same without touching your router.

## Playing

1. Hold BACK and press START in the main menu, and create an account (a gamertag, no password; the console
   keeps its key and signs in by itself from then on).
2. One player opens Custom Games, sets the network to **System Link** and hosts.
3. The others look at System Link's list of games: games hosted by anyone on the server are in it, beside those of the
   home network.

Consoles are introduced to each other and play directly where their routers allow it; otherwise the server carries the
game's traffic. Then the host's distance from the server adds to the lag. Everyone needs the same version of the game
and the map.

## HTTPS

Over `http://` the accounts' keys travel readable. For anything but a home network, give the server a certificate:

    python slopbox_server.py --port 443 --cert fullchain.pem --key privkey.pem

and use `HALO3_LIVE_SERVER=https://your.name.example`. The console knows Let's Encrypt's roots; for a certificate of
another issuer or your own, `HALO3_TLS_CA_FILE` names a PEM file with its root. The console's clock has to be right.

## Who can get in

Anyone who can reach the server can make an account, and everyone on it is everyone's friend: it is meant for a group
of people who know each other. Requests are checked and limited (20 new accounts an hour from one address, 32
connections an address), only signed-in consoles can use the relay, and it sends only to signed-in consoles. There are
no bans: to remove somebody, stop the server and delete their entry in `slopbox_accounts.json`.

## What it does not do

Matchmaking (its playlists need Bungie's title servers), ranks and statistics, file share.
