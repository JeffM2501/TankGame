# Deploying to tanks.realmsofslop.com

The master server (`services/central`) and one game server on a single Ubuntu
24.04 VPS that also runs another game, BlockQuest. They run as systemd
services behind the machine's own Caddy. `services/central/compose.yaml` isn't
used here: it brings its own Caddy, which would want the same ports.

| What | Where | Open to |
|---|---|---|
| Game server, `tankgame-server` | UDP 27650 | everyone |
| Its players in browsers | `127.0.0.1:27651` | everyone, through Caddy at `wss://tanks.realmsofslop.com/play/socket` |
| The browser version | `/opt/tankgame/current/web` | everyone, through Caddy at `https://tanks.realmsofslop.com/play/` |
| Master server, `tankgame-master` | `127.0.0.1:5080` | everyone, through Caddy at `https://tanks.realmsofslop.com` |
| Admin page | `127.0.0.1:5081` | an SSH tunnel only |
| PostgreSQL 18, database `tankgame` | this machine | the service's own Linux user, no password |

| On the VPS | Holds |
|---|---|
| `/opt/tankgame/releases/NAME`, `/opt/tankgame/current` | The releases, and a link to the one in use |
| `/etc/tankgame` | `master.env`, `server.json` (the rooms), the sign-in secrets |
| `/var/lib/tankgame-server` | The game server's identity key and DM list |
| `/var/log/tankgame-server` | The game server's log files and crash reports |
| `/var/backups/tankgame` | Nightly backups, two weeks |

## 1. Build and upload

Build and check the Linux package from a clean checkout (docs/RELEASE.md, step
4) and publish the service beside it. The folder's name is up to you:

```
dotnet publish services/central/TankGame.Central -c Release -r linux-x64 --no-self-contained -o dist/deploy-COMMIT/TankGame.Central
dotnet publish services/central/TankGame.Central.Admin -c Release -r linux-x64 --no-self-contained -o dist/deploy-COMMIT/TankGame.Central.Admin
```

with `TankGame-VERSION-linux-x64.tar.gz` and its `.sha256` in the same folder.
For the browser version (docs/WEB.md; leave it out and `/play` has nothing to show),
put `TankGame-VERSION-web.tar.gz` and its `.sha256` there too, built from the same
commit (docs/RELEASE.md, step 4). `release.sh` refuses one from another build.

Then, from the repository root:

```
ssh jeffm@147.125.241.176 mkdir -p tankgame-upload
scp -r dist/deploy-COMMIT deploy jeffm@147.125.241.176:tankgame-upload/
```

## 2. Install the master server

The sign-in apps' callbacks must be `https://tankgame.hopto.org/auth/callback/github`
(and `.../google`, `.../discord`): `Central__CallbackUrl` in `master.env` names the
address they are under, an older name of this machine ("Two names", below). Have their client ids and secrets ready, then on the VPS
(`ssh jeffm@147.125.241.176`):

```
sudo bash tankgame-upload/deploy/install-master.sh tankgame-upload/deploy-COMMIT
```

It backs up BlockQuest, installs .NET 10 and PostgreSQL 18 (from
PostgreSQL's own package repository, which it adds), asks for each provider's
id and secret (Enter skips one), starts the service, sets up the nightly
backup, and last adds `import /etc/caddy/tankgame.caddy` to the Caddyfile. If
Caddy refuses that, the old Caddyfile comes back. It can be run again after a
failure; nothing already set is lost.

Check that both answer:

```
curl https://tanks.realmsofslop.com/health
curl https://odyssey.hopto.org/health
```

`sudo bash tankgame-upload/deploy/oauth.sh github CLIENT_ID` (or `google`,
`discord`) sets or changes a provider later; it asks for the secret. The master
server's release must know the provider: Discord needs one newer than
`deploy-daf8773`.

## 3. Install the game server

```
sudo bash tankgame-upload/deploy/install-server.sh
```

It opens UDP 27650 in `ufw`; do the same in the provider's firewall if there
is one. The server prints a claim code, good for 30 minutes (see it again with
`journalctl -u tankgame-server | grep claim-server`; a restart makes a new
one). On your own computer, with a client from the same build, sign in, then:

```
client --central https://tanks.realmsofslop.com --claim-server CODE
```

and back on the VPS, approve it by the id the first command shows:

```
sudo tankgame-admin servers
sudo tankgame-admin approve ID
sudo tankgame-admin official ID on
```

Players need a client of the same build. Release builds use
`https://tanks.realmsofslop.com` unless told otherwise with `--central`.

## 4. The admin page

```
sudo tankgame-admin add-admin NAME
```

prints a one-time link for adding a passkey. Open it through a tunnel from
your own computer: `ssh -L 5081:127.0.0.1:5081 jeffm@147.125.241.176`.

## 5. Uptime checks

From a monitor outside the VPS. Use its keyword (page contains) kind: they must
send GET, as `/health` answers HEAD with 405, which a plain check may send.

| Page | Must contain | Fails when |
|---|---|---|
| `https://tanks.realmsofslop.com/health` | `ok` | the VPS, Caddy, the master server or the database is down |
| `https://tanks.realmsofslop.com/servers` | `"official":true` | the game server has dropped off the list |

## Day to day

| To | Run |
|---|---|
| See how they are | `systemctl status tankgame-master tankgame-server` |
| Read the logs | `journalctl -u tankgame-master -f`, `journalctl -u tankgame-server -f` |
| Use the game server's console | `echo help \| sudo tee /run/tankgame-server.console`; the answer is in its journal |
| Change the rooms | Edit `/etc/tankgame/server.json`, then `sudo systemctl restart tankgame-server` |
| Back up now | `sudo bash /opt/tankgame/bin/backup.sh` |
| Prove a backup restores | `sudo bash /opt/tankgame/bin/backup.sh check` (monthly) |

Backups hold secrets and stay on the VPS. Losing the machine loses them too:
set up the encrypted off-site copy in docs/OPERATIONS.md before relying on
this for real accounts.

## Updating and going back

Upload the new folder as in step 1, then:

```
sudo bash tankgame-upload/deploy/release.sh update tankgame-upload/deploy-COMMIT
```

It backs up, unpacks, switches and restarts both; matches in progress end. If
either doesn't start, it goes back by itself. To go back later:

```
sudo bash tankgame-upload/deploy/release.sh list
sudo bash tankgame-upload/deploy/release.sh use NAME
```

Database changes stay when you go back; they only add. The installed service
files, `master.env` and `server.json` aren't changed by an update: compare
them with this folder's when a release changes these.

### Two names

The deployment moved from `tankgame.hopto.org` to `tanks.realmsofslop.com`. The older
name must keep pointing here: the sign-in apps' callbacks are registered under it
(so if it lapses, nobody can sign in), and the 0.0.1 desktop game connects to it.
Both reach the same service; only `/play` on the older one leads to the newer. To
stop needing it for signing in, register `https://tanks.realmsofslop.com/auth/callback/PROVIDER`
with each provider, take `Central__CallbackUrl` out of `master.env` and restart
`tankgame-master`.

An install from before the move needs this once, **after** an update to a release
that knows `Central__CallbackUrl`. The site goes first, as the game server
reaches the master server through the new name:

```
sudo cp -p /etc/tankgame/master.env /root/master.env.before-move
sudo cp -p /etc/systemd/system/tankgame-server.service /root/tankgame-server.service.before-move
sudo cp -p /etc/caddy/tankgame.caddy /root/tankgame.caddy.before-move
sudo install -m 644 tankgame-upload/deploy/tankgame.caddy /etc/caddy/
sudo caddy validate --adapter caddyfile --config /etc/caddy/Caddyfile
sudo systemctl reload caddy
curl https://tanks.realmsofslop.com/health
```

Once that says `ok` (the certificate can take a minute), the rest; matches in progress end:

```
sudo sed -i -e '/^Central__CallbackUrl=/d' -e 's|^Central__WebUrl=.*|Central__WebUrl=https://tanks.realmsofslop.com/play/|' -e 's|^Central__PublicUrl=.*|Central__PublicUrl=https://tanks.realmsofslop.com\nCentral__CallbackUrl=https://tankgame.hopto.org|' /etc/tankgame/master.env
sudo install -m 644 tankgame-upload/deploy/tankgame-server.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl restart tankgame-master tankgame-server
```

The game server keeps its identity, approval and place on the list. To undo it,
put the three files back, then `daemon-reload`, restart both and reload Caddy.
Do that before going back to a release from before the move.

### Adding the browser version to an older install

An install from before the browser version needs three settings once, after an
update to a release that has it:

1. Add this line to `/etc/tankgame/master.env`:
   `Central__WebUrl=https://tanks.realmsofslop.com/play/`
2. Install the new service file and site:

```
sudo install -m 644 tankgame-upload/deploy/tankgame-server.service /etc/systemd/system/
sudo install -m 644 tankgame-upload/deploy/tankgame.caddy /etc/caddy/
sudo caddy validate --adapter caddyfile --config /etc/caddy/Caddyfile
```

3. If Caddy finds no fault, restart both (matches in progress end):

```
sudo systemctl daemon-reload
sudo systemctl restart tankgame-master tankgame-server
sudo systemctl reload caddy
```

Then `https://tanks.realmsofslop.com/servers` should show a `web_url` for the server,
and `https://tanks.realmsofslop.com/play/` the game. The sign-in apps need no new callbacks.
Don't go back to a release from before this without the old service file: it
stops at `--web-port`.

To restore the database from a backup, as root in the backup's folder:

```
systemctl stop tankgame-server tankgame-master
cd /var/backups/tankgame/DATE_TIME
runuser -u postgres -- dropdb tankgame
runuser -u postgres -- createdb -O tankmaster tankgame
runuser -u postgres -- pg_restore -d tankgame < tankgame.dump
systemctl start tankgame-master tankgame-server
```

## Taking it off the machine

`sudo systemctl disable --now tankgame-server.socket tankgame-server tankgame-master`,
delete the `import /etc/caddy/tankgame.caddy` line from `/etc/caddy/Caddyfile`
and `sudo systemctl reload caddy`. BlockQuest is untouched, and TankGame's data
stays until you delete the folders above.
