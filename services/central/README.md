# Central service

Accounts and signing in for TankGame (Phase 9; the design is in
`docs/CENTRAL_SERVICES.md`). C# / ASP.NET Core on .NET 10 with PostgreSQL,
through Npgsql and plain SQL.

| Path | What |
|---|---|
| `TankGame.Central/` | The service. `Migrations/*.sql` are applied in order at start-up |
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
| `GET /auth/providers` | The providers this service offers |
| `GET /me`, `PUT /me/name` | The signed-in account (`Authorization: Bearer ACCESS_TOKEN`) |

Access tokens last 15 minutes; refresh tokens 30 days, and each is good
once: a used one coming back revokes its whole session.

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
neither development nor the tests need real GitHub or Google apps. It is
refused outside the Development and Testing environments. Point the client at
it with `client --central http://127.0.0.1:5080`.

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

## GitHub and Google

Each provider needs an OAuth app registered by the service's operator:

- **GitHub**: Settings → Developer settings → OAuth Apps. Callback URL
  `https://YOUR-HOST/auth/callback/github`.
- **Google**: Google Cloud console → APIs & Services → Credentials → OAuth
  client ID, type "Web application". Authorized redirect URI
  `https://YOUR-HOST/auth/callback/google`.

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
| `github_client_secret`, `google_client_secret` | The OAuth secrets (empty files for a provider you don't use) |

then `TANKGAME_DOMAIN=central.example.org GITHUB_CLIENT_ID=... GOOGLE_CLIENT_ID=... docker compose up -d --build`.
Logs are JSON lines on standard output (`docker compose logs central`).
