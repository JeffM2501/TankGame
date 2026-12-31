# Central service

Accounts, signing in, game servers and join tickets for TankGame (Phase 9; the design is in
`docs/CENTRAL_SERVICES.md`). C# / ASP.NET Core on .NET 10 with PostgreSQL,
through Npgsql and plain SQL.

| Path | What |
|---|---|
| `TankGame.Central/` | The service. `Migrations/*.sql` are applied in order at start-up |
| `TankGame.Central.Admin/` | `tankgame-admin`, the admin tool: straight to the database, never on the internet |
| `TankGame.Central.Tests/` | xUnit tests against a real PostgreSQL |
| `Dockerfile`, `compose.yaml`, `Caddyfile` | How it runs on its server |

## Endpoints

| Endpoint | What |
|---|---|
| `GET /health` | `200` when the database answers |
| `GET /auth/start` | The game opens this in the browser: `provider`, `state`, `code_challenge`, `code_challenge_method=S256`, `redirect_uri=http://127.0.0.1:PORT/callback` |
| `GET /auth/callback/{provider}` | Where the provider sends the browser back |
| `POST /auth/token` | `grant_type=authorization_code` (`code`, `code_verifier`, `redirect_uri`) or `grant_type=refresh_token` (`refresh_token`) |
| `POST /auth/sign-out` | `refresh_token`: ends that session |
| `POST /auth/web/token`, `POST /auth/web/sign-out` | The browser version's, only from its own page: as the two above, with the refresh token in a cookie instead. Only with `Central:WebUrl` set |
| `GET /auth/providers` | The providers this service offers |
| `GET /me`, `PUT /me/name` | The signed-in account (`Authorization: Bearer ACCESS_TOKEN`) |
| `GET /servers` | The server list: approved servers, address proved, heard from in the last 90 s. `web_url`: where browsers connect, if they can |
| `POST /join` | Bearer. JSON `{"server_id": N}` or `{"address": "host[:port]"}`, and `"client_key"` (hex): a join ticket, and the server's address and key |
| `GET /tickets/keys` | The ticket-signing public keys game servers check tickets with |
| `POST /servers/apply` | Signed by the server: name, host, port. A new key gets a claim code |
| `POST /servers/claim` | Bearer. `{"code": "..."}`: the account owns that server |
| `POST /servers/heartbeat` | Signed by the server: rooms, players, the signed-in `accounts`, and `web_url` if it takes players in browsers (`wss://`, on the host it applied with; anything else is ignored). Proves the address first if needed. The reply has the `season`, `season_ends`, those players' rank `tiers` and their `sanctions` (`{"ID": {"ban": {"reason", "until"}, "mute": {...}}}`, `until` 0 = until lifted) |
| `POST /servers/reports` | Signed by an approved server: `reporter`, `reported`, `category`, `details` and the reported player's recent `chat` lines. `202`; `409 not_on_server` unless both had tickets for it in the last day |
| `POST /reports` | Bearer. `{"account_id": N}` or `{"name": "..."}`, `category` (`cheating`, `chat`, `name`, `griefing`, `other`), `details`: a report from outside a game. `202`; `429` past 10 an hour |
| `POST /servers/results` | Signed by an approved server: a finished match's result (`docs/CENTRAL_SERVICES.md`, Seasons). Answers `counted`, `not_counted` or `duplicate`; `422` if implausible |
| `GET /stats/seasons` | The current season, when it ends, and the seasons with ranks |
| `GET /stats/leaderboard` | `season`, `offset`, `limit` (at most 100): places, ratings and tiers |
| `GET /stats/me` | Bearer. `season`: your rating, tier, place and totals |
| `GET /friends` | Bearer. Friends with presence, requests in and out, blocks, and `appear_offline` |
| `POST /friends/requests` | Bearer. `{"name": "..."}`: a friend request (20 an hour); asking someone who asked you makes you friends |
| `POST /friends/accept` | Bearer. `{"account_id": N}` |
| `DELETE /friends/requests/{id}` | Bearer. Declines theirs or withdraws yours |
| `DELETE /friends/{id}` | Bearer. Unfriend |
| `POST /blocks`, `DELETE /blocks/{id}` | Bearer. Block (`{"account_id": N}` or `{"name": "..."}`) or unblock |
| `PUT /me/presence` | Bearer. `{"appear_offline": true\|false}` |
| `POST /social/ticket` | Bearer. A ticket for `GET /social?ticket=...`, good once and for 30 s: browsers can't send the bearer token there |
| `GET /social` | Bearer, or a ticket. The WebSocket for presence and friends chat (`docs/CENTRAL_SERVICES.md`) |

A game server signs its requests with its Ed25519 identity key: headers
`X-TankGame-Key` (hex), `X-TankGame-Time` (milliseconds) and
`X-TankGame-Signature`, over `TankGame server request v1`, the method, path,
time and the body's SHA-256, one per line. Times must be within 2 minutes and
rise from one request to the next.

Access tokens last 15 minutes; refresh tokens 30 days, and each is good
once: a used one coming back revokes its whole session. A banned account's
refresh gets `403 {"error": "banned", "reason", "until"}` (and the sign-in
callback sends the game `error=banned&reason=..&until=..`).

## A second name

`Central:CallbackUrl` is for a service that has two names: the address the sign-in
apps' callbacks are registered under, when that isn't `Central:PublicUrl` (empty,
the default: it is). Both must lead to this service. `https`, with no path.

## The browser version

`Central:WebUrl` is the address of its page, such as
`https://central.example.org/play/` (empty, the default: browsers can't sign
in). It must end in `/`, be on the same origin as `Central:PublicUrl`, and be
`https` (`http://localhost` will do in Development).
`docs/CENTRAL_SERVICES.md`, "In a browser", says why; `docs/WEB.md` how to try
it locally.

## The admin page

Moderation (reports, mutes and bans), servers and the audit log, for admins
signed in with a **passkey**. It answers only on `Central:AdminPort` and only
when `Central:AdminOrigin` is set (`docs/CENTRAL_SERVICES.md`, Moderation):

| Setting | Default | What |
|---|---|---|
| `Central:AdminOrigin` | empty (off) | The address admins' browsers use, e.g. `http://localhost:5081` through an SSH tunnel |
| `Central:AdminPort` | `5081` | The port it answers on; also add it to `ASPNETCORE_URLS`, bound to loopback |
| `Central:AdminSessionHours`, `Central:AdminIdleMinutes` | 8, 30 | How long a sign-in lasts |

The Development profile listens on `http://127.0.0.1:5081` too, with the
page switched on. Add yourself with the admin tool (below), open the link it
prints, and register a passkey (Windows Hello, a phone, or a security key).
From then on, sign in at `http://localhost:5081/admin`.

## Running it locally

You need the .NET 10 SDK and PostgreSQL. Make a database and a role for it
once (in `psql` as the `postgres` user; pick your own password):

```sql
CREATE ROLE tankgame LOGIN PASSWORD 'your-own-password';
CREATE DATABASE tankgame OWNER tankgame;
```

Put the password in your PostgreSQL password file rather than in a setting:
`%APPDATA%\postgresql\pgpass.conf` on Windows, `~/.pgpass` (mode 0600) on
Linux, one line each:

```
127.0.0.1:5432:*:tankgame:your-own-password
```

Then, from this folder:

```
dotnet run --project TankGame.Central --launch-profile Development --ConnectionStrings:Central "Host=127.0.0.1;Database=tankgame;Username=tankgame"
```

The Development profile listens on `http://127.0.0.1:5080` and turns on the
**fake identity provider**: a page that signs you in as any name you type, so
neither development nor the tests need real GitHub, Google or Discord apps. It is
refused outside the Development and Testing environments. Point the client at
it with `client --central http://127.0.0.1:5080`.

In Development, a claimed server is approved at once, and loopback and LAN
addresses can be listed (`Central:AutoApproveServers`,
`Central:AllowPrivateAddresses`; both refused outside Development and
Testing), so a local server shows up in the list:

```
server --central http://127.0.0.1:5080 --server-name "My Server"
```

then, signed in, `client --central http://127.0.0.1:5080 --claim-server CODE`
with the code the server prints.

## The admin tool

```
dotnet run --project TankGame.Central.Admin -- --db "Host=127.0.0.1;Database=tankgame;Username=tankgame" COMMAND
```

(or set `TANKGAME_ADMIN_DB` instead of `--db`).

| Command | What |
|---|---|
| `servers [STATUS]` | Servers, or those `unclaimed`, `pending`, `approved`, `refused` or `revoked` |
| `approve ID`, `refuse ID`, `revoke ID` | Decide on a claimed server; revoking delists it, stops its tickets and takes its results out of the ranks (approving puts them back) |
| `recalculate SEASON` | Replays a season's ranks (`2026-Q4`) from the stored results |
| `official ID on\|off` | Mark an official server |
| `rotate-ticket-key [--now]` | A new ticket-signing key; the old one stays published for 10 minutes (`--now`: not at all, after a leak) |
| `admins` | The admins and how many passkeys each has |
| `add-admin NAME` | A new admin (2-32 of `a-z 0-9 _ -`), and a one-time link (30 minutes) for adding their passkey |
| `enrol NAME` | Another link: a second passkey, or one to replace a lost one |
| `disable-admin NAME`, `enable-admin NAME` | Disabling signs them out and stops their passkeys |

Everything the tool changes goes in the audit log as `cli:USER`. The links
point at `TANKGAME_ADMIN_ORIGIN` (default `http://localhost:5081`). Mutes and
bans are made on the admin page, not here.

## Tests

The tests make a fresh database for each run and drop it afterwards. They
connect as the role `tankgame_test` (password from the password file), or to
whatever `TANKGAME_TEST_DB` names. Once, in `psql` as `postgres`:

```sql
CREATE ROLE tankgame_test LOGIN CREATEDB PASSWORD 'another-password';
```

and add `127.0.0.1:5432:*:tankgame_test:another-password` to the password
file. Then:

```
dotnet test
```

## GitHub, Google and Discord

Each provider needs an OAuth app registered by the service's operator:

- **GitHub**: Settings → Developer settings → OAuth Apps. Callback URL
  `https://YOUR-HOST/auth/callback/github`.
- **Google**: Google Cloud console → APIs & Services → Credentials → OAuth
  client ID, type "Web application". Authorized redirect URI
  `https://YOUR-HOST/auth/callback/google`.
- **Discord**: discord.com/developers/applications → New Application → OAuth2.
  Redirect `https://YOUR-HOST/auth/callback/discord`. It asks only for
  `identify`, and needs no bot.

The client ids are settings (`Central:GitHub:ClientId`,
`Central:Google:ClientId`); the secrets come from files
(`Central:GitHub:ClientSecretFile`, ...) or environment variables, never from
this repository. A provider with no id or secret is simply not offered.

## On a server

`compose.yaml` runs Caddy (HTTPS on 443, certificates from Let's Encrypt),
the service and PostgreSQL, with the database on an internal network nothing
else can reach. Make `secrets/` beside it (it is git-ignored) holding:

| File | Contents |
|---|---|
| `postgres_password` | The database password |
| `pgpass` | `postgres:5432:tankgame:tankgame:THE-SAME-PASSWORD` |
| `github_client_secret`, `google_client_secret`, `discord_client_secret` | The OAuth secrets (empty files for a provider you don't use) |

then `TANKGAME_DOMAIN=central.example.org GITHUB_CLIENT_ID=... GOOGLE_CLIENT_ID=... DISCORD_CLIENT_ID=... docker compose up -d --build`.
Logs are JSON lines on standard output (`docker compose logs central`).

The admin page is published on the machine's loopback only (port 5081).
From your own computer: `ssh -L 5081:127.0.0.1:5081 THE-SERVER`, then open
`http://localhost:5081/admin`. Backups, monitoring and what to do after a
leak are in `docs/OPERATIONS.md`.
