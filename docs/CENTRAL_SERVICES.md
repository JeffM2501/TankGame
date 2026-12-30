# Central services

How accounts, the server list, friends and seasons work, and how a player
signs in and joins a game server.

**Status:** Phase 9 work, partly built. Encrypted game traffic (milestone 2)
accounts with signing in (milestone 3, `services/central`), game servers,
the server list and join tickets (milestone 4), and friends, account blocks
and the seasonal DM list (milestone 5), seasons, results and ranks
(milestone 6), and moderation with its admin page and abuse limits
(milestone 7) are done. Hosting, backups, monitoring and the incident plan
are written up in `docs/OPERATIONS.md`, to be set up before launch.
`PLAN.md` holds the decisions and the full security requirements; if the two
disagree, the plan wins. Steps marked *(proposed)* fill in details the plan
leaves open.

## The parts

```mermaid
flowchart LR
    C[Game client]
    B[Player's web browser]
    O[Google / GitHub / Discord]
    subgraph central [Central service machine]
        P[Reverse proxy]
        S[Central service]
        D[(PostgreSQL)]
        P --> S --> D
    end
    G1[Official game servers]
    G2[Approved community servers]

    C -- HTTPS / WSS --> P
    B -- HTTPS --> P
    B -- sign in --> O
    S -- HTTPS --> O
    G1 -- HTTPS / WSS --> P
    G2 -- HTTPS / WSS --> P
    C -- encrypted ENet --> G1
    C -- encrypted ENet --> G2
```

| Part | What it does |
|---|---|
| **Central service** | Accounts, sign-in, server list, join tickets, friends, cross-server chat, season stats and ranks |
| **PostgreSQL** | Stores all of that. Never reachable from the internet |
| **Reverse proxy** | Handles HTTPS and renews the certificate. DDoS protection sits in front of it |
| **Game servers** | Run the rooms and matches, relay their own chat, report results. On separate machines from the central service |
| **Game client** | Signs in, gets tickets, plays |

The stack is C# / ASP.NET Core with PostgreSQL, in Linux Docker containers,
kept in this repo under `services/central/`. The client and game server reach
it with IXWebSocket over mbedTLS; game traffic is encrypted with libsodium.

### Who trusts whom

- The **central service** trusts nobody by default. It checks every request
  from clients and game servers, official or not.
- A **game server** trusts a player's identity only from a ticket signed by
  the central service.
- A **client** trusts a game server's identity only from the key the central
  service gave it, and treats everything the server sends as untrusted data.

### Keys and tokens

| Item | Held by | Used for | Lifetime |
|---|---|---|---|
| Access token | Client | Calls to the central service | Short |
| Refresh token | Client, in the OS credential store | Getting a new access token | Longer; replaced on each use, can be revoked |
| Join ticket | Client, then one game server | Proving who the player is to that server | About a minute, one use |
| Client connection key | Client | Ties a ticket to one connection | One connection |
| Server access key | Game server (private half); central service (public half) | Signing the server's requests, and proving its identity to clients | Until replaced or revoked |
| Ticket-signing key | Central service (private half); game servers (public half) | Signing join tickets | Rotated |
| OAuth client secrets | Central service | Talking to Google, GitHub and Discord | Rotated |

Access and refresh tokens only ever go to the central service, **never to a
game server**.

## Signing in

The player signs in with Google, GitHub or Discord in their normal web browser. The
game never sees their password, and the central service never stores one.

```mermaid
sequenceDiagram
    actor U as Player
    participant C as Game client
    participant B as Browser
    participant S as Central service
    participant O as Google / GitHub / Discord

    U->>C: Sign in
    C->>C: Make a PKCE secret and a state value,<br/>listen on 127.0.0.1
    C->>B: Open the sign-in page
    B->>S: Start sign-in (PKCE challenge, state)
    S->>B: Redirect to the provider
    B->>O: Player signs in and agrees
    O->>B: Redirect back with a provider code
    B->>S: Provider code
    S->>O: Exchange the code (with the client secret)
    O->>S: The player's provider account
    S->>S: Find or create the account
    S->>B: Redirect to 127.0.0.1 with a one-time code
    B->>C: One-time code and state
    C->>C: Check the state matches
    C->>S: One-time code and PKCE secret
    S->>C: Access token and refresh token
    C->>C: Save the refresh token in the OS credential store
```

- **PKCE** means a stolen one-time code is useless without the secret, which
  stays in the client until the last step.
- **`state`** stops someone tricking the client into finishing a sign-in it
  didn't start.
- The central service does the exchange with the provider, so no OAuth client
  secret ships with the game. *(proposed)*

**Next time**, the client uses its saved refresh token to get a new access
token, with no browser. If that is refused (expired, revoked, or already
used), the player signs in again. **Signing out** revokes the refresh token
and deletes the saved copy.

After signing in, the client opens a WSS connection for friends, presence and
friends chat. These work from the main menu too.

### In a browser

The browser version (`docs/WEB.md`) signs in the same way, with these differences:

- Its page is on the service's own origin (`Central:WebUrl`), and sign-ins may
  come back to `signed-in.html` beside it: that one address, besides the
  desktop's loopback one. The window that opened hands the code to the game.
- The page never sees its refresh token. It is in an `HttpOnly`,
  `SameSite=Strict` cookie that only `/auth/web/*` gets, and those answer only
  requests whose `Origin` is the game's page. A web sign-in's code is refused
  at `/auth/token`, which would hand the refresh token over.
- A browser can't send an `Authorization` header with a WebSocket. It asks
  `/social/ticket` for a ticket, good once and for 30 seconds, and opens
  `/social?ticket=...`.
- It reaches game servers by WebSocket, so only those that give a `web_url` in
  their heartbeats. That address must be `wss://` on the host the server
  applied with, or it is left out. Join tickets, server keys and the encryption
  inside the connection are the same as on desktop.

## Joining a game server

There is one way to join. Picking from the server list and typing an address
differ only in how the server is named; the central service then does the same
checks.

```mermaid
sequenceDiagram
    participant C as Game client
    participant S as Central service
    participant G as Game server

    C->>C: Make a connection key pair
    C->>S: Join (server or address, access token,<br/>public connection key)
    S->>S: Check the player, find the approved server
    S->>C: Server address, server public key, join ticket
    C->>G: Start the encrypted handshake
    G->>C: Prove your address (nothing reserved yet)
    C->>G: Address proof, key exchange
    G->>C: Key exchange, signed with the server's key
    C->>C: Check it is the key the central service gave
    Note over C,G: Everything from here is encrypted
    C->>G: Join ticket
    G->>G: Check the ticket
    C->>G: Hello (loadout, room)
    G->>C: Welcome (room, map, content list)
    C->>G: Request any missing content
    G->>C: Content
    C->>G: Ready
    G->>C: Joined (your tank)
```

The steps from `Hello` to `Joined` are how the game connects today. Phase 9
puts the ticket and the encryption in front of them.

**What a ticket holds**: a ticket id, the player's account id and display
name, the server it is for, the client's public connection key, and its expiry
time, all signed by the central service. As bytes (little-endian):

| Field | Bytes |
|---|---|
| `TGT1` | 4 |
| Ticket-signing key id | 4 |
| Ticket id | 16 |
| Account id | 8 |
| Server's public key | 32 |
| Client's connection key (its X25519 exchange key) | 32 |
| Expiry, Unix seconds (60 s after issue) | 8 |
| Name length, name (UTF-8) | 1 + up to 32 |
| Ed25519 signature over everything before it | 64 |

The ticket goes in `Hello` (the client's first message once the connection is
encrypted), so in the diagram "Join ticket" and "Hello" are one message.

**What the game server checks**, using only the central service's public key:

1. The signature is valid.
2. The ticket is for this server.
3. It hasn't expired.
4. It belongs to the connection key this client is using.
5. Its id hasn't been used before.

Any failure ends the connection. The player's identity and name come from the
ticket, never from `Hello`.

**Moving between rooms** on the same server needs no new ticket. Reconnecting,
or joining another server, does.

### When something goes wrong

| Problem | What happens |
|---|---|
| Address isn't registered, or its server isn't approved or was revoked | The central service refuses; the client doesn't connect |
| Central service can't be reached | New joins fail. Matches in progress carry on |
| Server can't prove its key | The client disconnects before sending its ticket |
| Ticket refused | The server disconnects the client, which can ask for a new ticket |

The client **never** falls back to an unverified connection.

## Game servers

### Community servers

```mermaid
flowchart LR
    A[Owner applies<br/>from their account] --> R{Admin<br/>reviews}
    R -- approved --> K[Server's public key<br/>is registered]
    R -- refused --> X[Not listed]
    K --> V[Owner proves control<br/>of the address]
    V --> L[Listed and joinable]
    L -- key revoked --> X
```

The server's private key is made on the server and never leaves it: it is
the identity key the server already proves in the handshake. Without an
approved key, a server isn't listed, gets no join tickets and can't report
results. The server list marks which servers are official and which are
community-run.

How it runs: a server started with `--central URL` applies at each start
with a signed request; a key the service hasn't seen gets a claim code,
printed in the server's log, which its owner claims from their account
(`client --claim-server CODE`) within 30 minutes. That makes the
application; an admin then approves it with the admin tool. Its first
heartbeat after that has the service send a challenge to the game port by
UDP, answered with a signature by the server's key: that proves the address.
Only public IPv4 addresses are listed. A server that moves to another
address or port proves it again.

### While running

Each server signs its requests to the central service with its access key. It
sends regular heartbeats (rooms, players, map) to stay in the server list, and
reports match results.

### Local servers with no auth

For debugging, bots and automated tests, a server can be started with an
explicit no-auth option. It needs no key and never contacts the central
service. Players join by address under any name, after explicitly choosing
"local server, no auth" in the client, which sends no ticket or token. It isn't
listed and doesn't count towards seasons. A server never switches to this mode
by itself.

## Chat

| Chat | Path | Who can read it |
|---|---|---|
| Room chat | Client → game server → clients | Players in the room, the server's operator |
| DMs on the same server | Client → game server → client | The two players, the server's operator |
| Friends, across servers | Client → central service → client | The two friends, the central service |

The list of players you can DM on a server resets at the end of each season.
In your own room you can DM anyone; in another room, only players who have
messaged you this season. The game server keeps that list and learns the
season from its heartbeat replies.

Friends chat skips game servers so a community server can't read or forge it.
The central service enforces friendship, blocks and rate limits on it, and
stores none of it: a friend who is offline (or appears offline) doesn't get it.

### Friends

Requests, accepting, removing and blocking are REST calls; everything live
goes over one WebSocket per client, `/social`, opened with the access token
(reopened with a fresh one when it expires). Messages are JSON with a `type`:

| From | Type | What |
|---|---|---|
| Client | `where` | `server_id`, `in_game`, `room`: where friends see you |
| Client | `chat` | `to`, `text` |
| Service | `presence` | A friend's `online`, `server_id`, `server_name` (approved servers only), `in_game`, `room` |
| Service | `friends` | The lists changed: fetch them again |
| Service | `chat`, `chat_sent` | A message from a friend, or yours as delivered (cleaned) |
| Service | `chat_refused` | `reason`: `offline`, `not_friends`, `too_fast` or `empty` |

Blocks are the account's. A block is never revealed: a friend request either
way answers "sent" and goes nowhere, and blocking ends any friendship and
requests between the two. Signed in on a server with accounts, the client
sends its blocked account ids to the game server, which keeps the blocked
player's room and team chat from the blocker, delivers their DMs to nobody
(they look sent), and refuses the blocker's DMs to them.

"Appear offline" shows you as offline to friends and refuses chat to you.

## Seasons

Seasons are calendar quarters in UTC (`2026-Q4` runs from 1 October to 1
January), worked out by the central service; game servers get the season and
when it ends in every heartbeat reply.

Results from official and approved community servers count the same. The
central service accepts a result only if:

- it is signed with an approved server's key, and
- every player in it joined that server with a valid ticket.

A ticket proves a player was there, not that the score is honest. So results
also go through plausibility checks, there is a limit on the rank gained
through any one server, and each result is stored with the server that sent
it. If a server turns out to be dishonest, its key is revoked, its results are
removed and ranks are recalculated.

How it works:

- **Reporting.** When an FFA, TDM or CTF match ends, the game server sends
  `POST /servers/results` (signed like its other requests): a random report
  id, room, map, mode, teams, team scores, length, end time, and for each
  signed-in player the account, the join ticket's id, team, score, kills,
  deaths, captures and seconds played. A player who leaves and comes back is
  one entry. It retries for 10 minutes if the service can't be reached.
- **Checks.** The service records every ticket it issues. A report is
  refused (422) if it is implausible: a length outside 30 s to 3 h, an end
  more than 15 minutes ago, over 64 players, or kills, deaths, captures or
  score beyond what the player's time allows. Players whose ticket the
  service didn't issue for that server and account, around that match, are
  left out. The same report id twice from one server counts once.
- **What counts.** A player is rated if in the match at least half of it.
  A match counts only with two rated players (on two teams in team modes);
  otherwise it is answered "not counted" and not stored. Bots never count.
- **Rating.** A skill rating per season, starting at 1000: pairwise Elo
  (K 32). In FFA every other rated player is an opponent, compared by score;
  in team modes the other teams' players, compared by team score. Tiers:
  Bronze under 950, Silver under 1100, Gold under 1250, Platinum under 1400,
  then Diamond, shown after 5 placement matches.
- **The per-server limit.** Each season, a player's gains through one server
  count in full up to 200, and a quarter past that. Losses always count.
- **Recalculation.** Revoking (or approving again) a server replays its
  seasons from the stored results without the revoked servers' results;
  `recalculate SEASON` in the admin tool does the same on demand.
- **Showing it.** Heartbeats name the signed-in accounts on a server, and
  their replies carry those players' tiers, which the server puts on their
  tanks (on everyone's scoreboard). Clients read `/stats/seasons`,
  `/stats/leaderboard` and `/stats/me`.

## Moderation

Players report each other; admins look at the reports on a private admin page
and mute or ban accounts. Everything admins do is in an audit log.

### Reports

- **In a game**: `/report NAME cheating|chat|name|griefing|other [what
  happened]`. The game server keeps each player's received chat (lines from
  signed-in players, as said before the word filter) **in memory only, for
  two minutes, at most 50 lines**. A report goes to the central service signed
  by the server, with the reported player's lines that the reporter saw. The
  service takes it only if both players got join tickets for that server in
  the last day, keeps only the reported player's lines, and cleans them.
- **Outside a game**: `POST /reports` with the player's access token (no chat
  is attached).
- Limits: 10 reports an hour per player; the same player reported again by
  the same reporter within ten minutes counts once (and is still answered
  "received", so it says nothing about the limit).
- Kept: the chat in a report for **90 days**, then deleted; closed reports for
  a year.

### Mutes and bans

Account-wide, timed (an end time) or until lifted, each with a reason the
player is shown.

| | Mute | Ban |
|---|---|---|
| Room chat and DMs on game servers | Refused, with the reason | Dropped from the server |
| Friends chat | Refused ("muted") | Friends socket closed |
| Signing in, refreshing, join tickets | Allowed | Refused with the reason and end time |

- Game servers learn of them in **heartbeat replies**, which name the mutes
  and bans of the players they listed; a new player brings the next heartbeat
  forward. So a banned player is dropped within one heartbeat (30 seconds),
  and a lifted mute ends the same way.
- A ban deletes the account's access tokens at once. Its refresh tokens are
  kept unused: when the ban ends or is lifted, the game signs back in by
  itself.

### The admin page

- On its **own port** (`Central:AdminPort`, 5081), bound to loopback or a VPN,
  never the internet; admins reach it through an SSH tunnel. The public port
  answers `/admin` with 404, as does the admin port behind the proxy.
- **Passkeys only** (WebAuthn, user verification required). The admin tool
  adds an admin and prints a one-time link (30 minutes) for registering a
  passkey; there are no passwords.
- Sessions: an `HttpOnly`, `SameSite=Strict` cookie, 8 hours at most and 30
  minutes idle. Every POST must come from the page itself (its `Origin`); a
  strict content security policy; player text is only ever shown as text.
- Pages: open and closed reports with their chat, account lookup with its
  sanctions and reports, mute and ban (with a length and reason) and lift,
  server approval, and the audit log.
- The **audit log** has every admin sign-in (and refused one), sanction,
  report decision, server decision, and every change made with the admin
  tool (as `cli:USER`). Rows are only ever added.

### Abuse limits

Besides the per-address rate limits on every endpoint group: at most 5 new
accounts per address a day, 10 new server keys per address a day, 10 claim
attempts per account a day, 20 join tickets per account a minute, 20 friend
requests an hour, and the chat limits. Per-address counts are kept in memory
only, never stored.

## Privacy

- No passwords are stored, and as little personal data as possible.
- A game server's operator can see its players' IP addresses. Players are told
  this.
- Chat is not kept, except the lines a report attaches (deleted after 90 days).
  Game servers hold the last two minutes of received chat in memory for
  reports.
- Addresses used for abuse limits are held in memory for a day at most.

## Still open

- The exact game traffic handshake (sketched in PLAN, Phase 9 milestone 2).
- Hosting with DDoS protection that passes WSS, and UDP flood filtering for
  game servers: compared in `docs/OPERATIONS.md`, chosen at launch.
- Exact lifetimes for access and refresh tokens.
