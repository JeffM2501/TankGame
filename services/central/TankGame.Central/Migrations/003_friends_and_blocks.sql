-- Friends, friend requests and blocks (Phase 9 milestone 5).
-- A friendship is stored once, lower account id first.

CREATE TABLE friendships (
    low_id      bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    high_id     bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    created_at  timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (low_id, high_id),
    CHECK (low_id < high_id)
);
CREATE INDEX friendships_by_high ON friendships (high_id);

CREATE TABLE friend_requests (
    from_id     bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    to_id       bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    created_at  timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (from_id, to_id),
    CHECK (from_id <> to_id)
);
CREATE INDEX friend_requests_to ON friend_requests (to_id);

-- Requests sent, kept for the rate limit even after they're answered.
CREATE TABLE friend_request_log (
    from_id     bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    sent_at     timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX friend_request_log_by_sender ON friend_request_log (from_id, sent_at);

CREATE TABLE blocks (
    account_id  bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    blocked_id  bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    created_at  timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (account_id, blocked_id),
    CHECK (account_id <> blocked_id)
);
CREATE INDEX blocks_by_blocked ON blocks (blocked_id);

ALTER TABLE accounts ADD COLUMN appear_offline boolean NOT NULL DEFAULT false;
