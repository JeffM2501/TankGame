# Operations

Running the central service and official game servers in public: where they
are hosted, backups, monitoring, keeping dependencies current, and what to do
when a key leaks or the service is breached.

**Status:** Phase 9 milestone 7. The code and configuration are in the repo;
the accounts and services below (hosting, off-site storage, monitoring, the
outside review) are chosen and set up **before launch**, using the
checklist at the end. Nothing here has been signed up for yet.

## Hosting

Two different jobs, which may well go to different providers:

- **The central service** (HTTPS and WebSockets on 443). It needs DDoS
  protection that passes WebSockets (WSS) through, and its origin address
  kept private.
- **Official game servers** (encrypted ENet on UDP 27650). They need UDP flood
  filtering in front of the game port, and a low-latency spot near players.
  Game servers' addresses are public by nature (the server list names them).

| Option | Central service | Game servers | Notes |
|---|---|---|---|
| **Cloudflare proxy** (in front of any host) | Yes: proxies HTTPS and WebSockets on every plan, hides the origin | No (UDP needs Spectrum, an enterprise product) | The usual answer for the central service. Lock the origin's firewall to Cloudflare's address ranges, or use a Cloudflare Tunnel so the origin has no open ports at all |
| **OVHcloud** (VPS, bare metal, "Game" servers) | Yes, with its standard anti-DDoS | Yes: the Game range adds a UDP game firewall in front | Network-level protection is included; the game firewall's rules are set per port in its control panel |
| **Hetzner** (cloud and dedicated) | Behind Cloudflare | Basic volumetric protection only, nothing game-aware | Cheap and good for the central service behind Cloudflare; weaker for game servers under attack |
| **Gcore, Path.net and similar** | Possible | Yes: filtering made for game UDP | Specialists; cost more; worth a quote if attacks become routine |
| **AWS / Google Cloud / Azure** | Yes (with a load balancer and their DDoS layer) | Possible, but UDP protection beyond the basic tier costs a lot | Most flexible, most expensive, most to configure |

**Suggested starting point** (check current terms and prices first): the
central service on a small VPS (OVHcloud or Hetzner) behind Cloudflare, with
its firewall open only to Cloudflare (or a Cloudflare Tunnel) and SSH; the
official game servers on OVHcloud Game servers with the game firewall on for
UDP 27650. PostgreSQL stays on the central service's machine, on Docker's
internal network (`services/central/compose.yaml`), reachable from nowhere
else.

Whatever is chosen, these hold:

- The admin page is never exposed: port 5081 is published on the machine's
  loopback only; admins use `ssh -L 5081:127.0.0.1:5081 HOST`.
- SSH: keys only, no passwords, no root login; ideally reachable only
  through a VPN or the provider's console.
- Automatic security updates for the OS (`unattended-upgrades`), and the
  containers rebuilt monthly (`docker compose pull && docker compose up -d --build`).
- `Central:TrustedProxies` set to the proxy's addresses, so rate limits see
  players' real addresses and nobody else can claim one.

The first deployment, `tanks.realmsofslop.com`, runs both on one VPS beside
another game, as systemd services with that machine's own Caddy instead of
`compose.yaml`: [deploy/README.md](../deploy/README.md) says how to install,
update, roll back and back it up. It is meant for playtests, not a public
launch.

## Cheats and floods

What a game server does about hostile clients by itself, so that they don't
spoil the game for the others:

- **The server decides everything.** Clients send inputs; positions, damage,
  cooldowns, ammo and scores are the server's, and enemies a player can't see
  aren't sent to them.
- **Lag compensation** goes back as far as the player's measured ping and the
  drawing delay explain, at most 333 ms. A player who fakes a high ping can
  still reach that most.
- **Loadouts** change in the spawn zone only 3 s after firing or being hurt and
  5 s after the last change. **Leaving** (or disconnecting) within 5 s of an
  enemy's hit is a death; coming straight back waits out the respawn.
- **Budgets per client** (`RoomManager.h`): 240 messages and 60 KB a second,
  with room for bursts, and tighter ones for room lists, moves, new rooms,
  loadouts, downloads and block lists. A client far over them is dropped.
- **Per address** (`Transport.cpp`): connections, key exchanges and
  address checks. Data a client doesn't take is capped at 4 MB.
- **Deadlines:** 5 s for the key exchange, 10 s to say Hello, 5 s to go once
  told to, 150 s of silence.

What it can't do: tell an aimbot from a good shot (the turret follows the
player's aim at once, for everyone), or keep a flood larger than the line from
filling it, which is what the filtering above is for. `/report`, `kick` and
bans deal with the first.

## Backups

The database holds accounts, friends, servers and their keys, seasons,
reports and the audit log, **and the ticket-signing secret keys**. A backup
is therefore as sensitive as the database: it is encrypted before it leaves
the machine, with a key that is not on the machine.

- **What**: `pg_dump` of the `tankgame` database, custom format, nightly.
- **Encryption**: [age](https://age-encryption.org) to a public key; the
  private key is kept offline (a password manager and a printed copy), never
  on the server.
- **Where**: object storage at a different provider from the host (for
  example Backblaze B2 or another S3-compatible store), in a bucket with
  object lock or versioning, written by a key that can add but not delete.
- **Kept**: 30 nightly, 12 monthly.
- **Restore tested** monthly, and after any change to the schema or the
  backup itself.

### Setting it up (once, at launch)

On your own computer: `age-keygen -o tankgame-backup.key` prints the public
key (`age1...`). Keep the `.key` file offline; put only the public key on the
server. On the server, install `age` and `rclone`, configure an rclone remote
for the storage (with an add-only key), and add a nightly cron job running:

```sh
#!/bin/sh
# /etc/cron.daily/tankgame-backup (chmod 700). Dumps, encrypts, uploads.
set -eu
cd /srv/tankgame/services/central
stamp=$(date -u +%Y-%m-%dT%H%MZ)
docker compose exec -T postgres pg_dump -U tankgame -d tankgame -Fc \
  | age -r "$(cat /etc/tankgame/backup-recipient)" \
  | rclone rcat "backup:tankgame-backups/nightly/tankgame-$stamp.dump.age"
```

The storage's lifecycle rules do the keeping and expiring (30 days for
`nightly/`; copy the first backup of each month to `monthly/`, kept a year).
A backup that didn't happen raises an alert (below).

### Restoring (and the monthly test)

On a machine with Docker, never the live server for a test:

```sh
rclone copy backup:tankgame-backups/nightly/tankgame-STAMP.dump.age .
age -d -i tankgame-backup.key tankgame-STAMP.dump.age > tankgame.dump
docker run -d --name restore-test -e POSTGRES_PASSWORD=throwaway postgres:18
docker exec -i restore-test sh -c 'until pg_isready -U postgres; do sleep 1; done; createdb -U postgres tankgame'
docker exec -i restore-test pg_restore -U postgres -d tankgame --no-owner < tankgame.dump
docker exec restore-test psql -U postgres -d tankgame -c \
  "SELECT (SELECT count(*) FROM accounts) AS accounts, (SELECT max(at) FROM audit_log) AS last_audit,
          (SELECT max(version) FROM schema_migrations) AS schema"
docker rm -f restore-test && shred -u tankgame.dump
```

The counts should look right and the last audit entry should be from the
night of the backup. Write the date and result in the operations log. For a
real restore: stop the `central` container, restore into the live
`postgres` container the same way (after `DROP DATABASE tankgame; CREATE
DATABASE tankgame OWNER tankgame;`), start `central` (it applies any newer
migrations), then rotate the ticket key (`rotate-ticket-key --now`) if the
backup may have been exposed.

## Monitoring and alerts

The service logs JSON lines to standard output; `GET /health` answers 200
when the database does.

| Check | How | Alert when |
|---|---|---|
| Up | An outside uptime monitor on `https://HOST/health`, every minute | Two failures in a row |
| Server list | The same monitor on `/servers` | Empty for 10 minutes while official servers should be up |
| Errors | Log shipping (for example Grafana Cloud or a self-hosted Loki) and a query on level `Error` | More than 10 in 5 minutes |
| Sign-in failures | Log lines from `AccountStore` and `SignIn` | A sudden rise (credential stuffing or a provider outage) |
| Rate limits | 429 answers in the access log | A sustained rise from one address range |
| Admin activity | `audit_log`: `sign_in_refused`, sanctions, server decisions | Any `sign_in_refused`; any admin action at an unusual hour |
| Backups | The newest object in the backup bucket | Older than 26 hours |
| Disk | The host's agent | Over 80% |
| Certificates | Caddy renews them; the uptime monitor checks expiry | Less than 14 days left |
| Game servers | Their heartbeats (the server list) and the host's UDP traffic graphs | An official server missing for 5 minutes; inbound UDP far above normal |

The game server writes a log file per run, and a report if it crashes, in
`~/.local/share/TankGame/TankGame/logs` of the user it runs as, or the folder
`TANKGAME_LOGS` names (in a container, a volume, or they go with it). The
newest 10 runs are kept. Players' names are in them, but not their chat.

Alerts go to email and a phone push (most monitors do both). Someone must
own the pager: with one operator, that is them; say so in the launch notes.

## Dependencies and secrets

- **NuGet** (the central service): Dependabot opens weekly update pull
  requests (`.github/dependabot.yml`); CI fails on packages with known
  vulnerabilities (`dotnet list package --vulnerable`).
- **Vendored C++ libraries** (`vendor/`): monthly, check each library's
  releases and security advisories (libsodium, mbedTLS, ENet, IXWebSocket,
  nlohmann/json, cgltf, RmlUi, FreeType, SDL3, spdlog, BLAKE3) and update any
  with a fix that touches untrusted input. mbedTLS and libsodium first.
- **CI actions**: Dependabot, weekly.
- **Secrets**: CI runs gitleaks on every push; also turn on GitHub's secret
  scanning and push protection for the repository (Settings → Code security).
  Secrets live only in `services/central/secrets/` on the server (git-ignored)
  and in the OAuth providers' consoles.
- **Fuzzing**: CI fuzzes every message, the handshake, snapshots, tickets,
  and the map and model parsers for a minute each on every push
  (`fuzz/README.md`); run longer sessions before a release.

## When a key leaks

Act first, then investigate. Every step below is logged in the audit log
(tool commands as `cli:USER`).

| What leaked | Do at once | Then |
|---|---|---|
| **Ticket-signing key** (the database, a backup, the server) | `tankgame-admin rotate-ticket-key --now`: a new key signs, the old ones stop being published; game servers drop them within 5 minutes | Find how it leaked. Players notice nothing (old tickets last a minute) |
| **A game server's key** | `tankgame-admin revoke ID`: delisted, no more tickets for it, its results leave the ranks | The owner makes a new key (delete the server's key file), applies again and claims it; approve the new one once you trust it |
| **An admin's passkey or session** (a lost device) | `tankgame-admin disable-admin NAME`: signed out, passkeys stop | Review their audit entries; `enable-admin NAME` and `enrol NAME` for a new passkey |
| **OAuth client secret** (GitHub, Google, Discord) | Make a new secret in the provider's console, delete the old one, replace the file in `secrets/`, `docker compose up -d` | Check the provider's logs for misuse |
| **Database password** | Change it (`ALTER ROLE tankgame PASSWORD ...` in the postgres container), update `secrets/pgpass` and `secrets/postgres_password`, restart `central` | The database is on an internal network, so also find out how anyone reached it |
| **Players' sessions** (the database was read) | Tokens are stored hashed, so a copy can't be used; to be safe, sign everyone out: `DELETE FROM access_tokens; DELETE FROM refresh_tokens;` | Players sign in again; nothing else is lost |
| **The backup encryption key** | Make a new age key pair, put the new public key on the server | Delete backups made with the old key once new ones exist |

## If the service is breached

1. **Contain.** Take the central service off the internet (stop `caddy`, or
   firewall 443) if an attacker may still be in. Game servers keep running
   their current matches; new joins fail until it's back.
2. **Keep the evidence.** Before changing anything else: snapshot the
   machine's disk at the provider, copy the logs (`docker compose logs`) and
   the audit log (`COPY audit_log TO STDOUT`), and note the time.
3. **Rotate everything** in the table above: ticket key (`--now`), OAuth
   secrets, database password, all sessions, every admin's passkeys (disable,
   enrol again), and the SSH keys of the machine. If the machine itself was
   taken over, rebuild it from scratch and restore the last backup from
   before the breach.
4. **Work out what was seen.** The database holds display names, sign-in
   provider ids (not emails or passwords), friends and blocks, match results,
   reports (with up to 90 days of reported chat) and the audit log. It holds
   no passwords, no payment details and no IP addresses.
5. **Tell people.** Players, in the game's news and by the channels the game
   uses, plainly: what happened, what was exposed, what they should do (for
   most breaches: nothing; they sign in again). If players in the EU or UK
   were affected and personal data was exposed, the supervisory authority
   must be told within 72 hours (GDPR article 33); get advice on this early.
6. **Review.** Write up the cause and the fix; add a test or a fuzz target
   for it; update this document.

## Before launch

- [ ] Hosting chosen and set up as above; the origin reachable only through
      the proxy; SSH locked down.
- [ ] A **staging** copy (its own machine, database and OAuth apps; never
      production data) that matches production.
- [ ] Attacks on staging, by us: rate limits and abuse limits hold
      (sign-ups, joins, friend requests, chat, reports, applications);
      forged and replayed server requests and tickets are refused; the
      admin page can't be reached from outside or without a passkey; UDP
      floods at a game server are filtered; a load test of sign-in, the
      server list and joins at several times the expected players.
- [ ] Fuzzing: an hour per target with no findings.
- [ ] Backups running, and one restore tested and recorded.
- [ ] Monitoring and alerts on, and someone who answers them.
- [ ] An **outside review** of the central service, the handshake and the
      admin page by someone who didn't build them, with its findings fixed.
- [ ] GitHub secret scanning and push protection on; Dependabot running.
- [ ] Privacy notice for players (what is kept, reports' chat for 90 days,
      server operators seeing IP addresses).
