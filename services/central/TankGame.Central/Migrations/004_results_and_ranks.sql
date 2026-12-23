-- Phase 9 milestone 6: match results, season stats and ranks.

-- Every join ticket issued, so a result can show its players joined that
-- server with one. Kept two days.
CREATE TABLE issued_tickets (
    id bytea PRIMARY KEY CHECK (length(id) = 16),
    account_id bigint NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    server_id bigint NOT NULL REFERENCES servers (id) ON DELETE CASCADE,
    issued_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX issued_tickets_by_time ON issued_tickets (issued_at);

-- A finished match as a game server reported it (signed). Results from a
-- revoked server stay, for the record, but no longer count.
CREATE TABLE match_results (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    server_id bigint NOT NULL REFERENCES servers (id),
    report_id bytea NOT NULL CHECK (length(report_id) = 16), -- the server's own id: a resend is one result
    season text NOT NULL,
    room text NOT NULL,
    map text NOT NULL,
    mode text NOT NULL CHECK (mode IN ('ffa', 'tdm', 'ctf')),
    teams integer NOT NULL CHECK (teams BETWEEN 1 AND 4),
    duration real NOT NULL,
    team_scores integer[] NOT NULL,
    ended_at timestamptz NOT NULL,
    received_at timestamptz NOT NULL DEFAULT now(),
    UNIQUE (server_id, report_id)
);
CREATE INDEX match_results_by_season ON match_results (season, id);

-- The signed-in players in a result. Rated: in the match at least half of
-- it, with a ticket for that server. Outcome and rating change are worked
-- out again when a season is recalculated.
CREATE TABLE match_players (
    result_id bigint NOT NULL REFERENCES match_results (id) ON DELETE CASCADE,
    account_id bigint NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    team integer NOT NULL,
    score integer NOT NULL,
    kills integer NOT NULL,
    deaths integer NOT NULL,
    captures integer NOT NULL,
    seconds real NOT NULL,
    rated boolean NOT NULL,
    outcome text CHECK (outcome IN ('win', 'loss', 'draw')),
    rating_change real NOT NULL DEFAULT 0,
    PRIMARY KEY (result_id, account_id)
);
CREATE INDEX match_players_by_account ON match_players (account_id);

-- Each player's season: rating (pairwise Elo from 1000) and totals. Derived
-- from the results, so it can be rebuilt.
CREATE TABLE season_stats (
    season text NOT NULL,
    account_id bigint NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    rating real NOT NULL DEFAULT 1000,
    peak real NOT NULL DEFAULT 1000,
    matches integer NOT NULL DEFAULT 0,
    wins integer NOT NULL DEFAULT 0,
    losses integer NOT NULL DEFAULT 0,
    draws integer NOT NULL DEFAULT 0,
    kills integer NOT NULL DEFAULT 0,
    deaths integer NOT NULL DEFAULT 0,
    captures integer NOT NULL DEFAULT 0,
    score bigint NOT NULL DEFAULT 0,
    seconds real NOT NULL DEFAULT 0,
    PRIMARY KEY (season, account_id)
);
CREATE INDEX season_stats_by_rating ON season_stats (season, rating DESC);

-- Rating gained through each server, for the per-server limit.
CREATE TABLE season_server_gains (
    season text NOT NULL,
    account_id bigint NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    server_id bigint NOT NULL REFERENCES servers (id),
    gained real NOT NULL DEFAULT 0,
    PRIMARY KEY (season, account_id, server_id)
);
