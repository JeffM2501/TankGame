-- Phase 9 milestone 7: moderation. Admins (who sign in to the private admin
-- page with a passkey), the audit log of everything they do, players'
-- reports, and the mutes and bans admins hand out.

CREATE TABLE admins (
    id         bigserial   PRIMARY KEY,
    name       text        NOT NULL UNIQUE CHECK (name ~ '^[a-z0-9_-]{2,32}$'),
    created_at timestamptz NOT NULL DEFAULT now(),
    disabled   boolean     NOT NULL DEFAULT false
);

-- Passkeys (WebAuthn credentials). Only the public key is kept.
CREATE TABLE admin_credentials (
    id           bytea       PRIMARY KEY CHECK (length(id) BETWEEN 16 AND 1023),
    admin_id     bigint      NOT NULL REFERENCES admins (id) ON DELETE CASCADE,
    public_key   bytea       NOT NULL,
    sign_count   bigint      NOT NULL DEFAULT 0,
    created_at   timestamptz NOT NULL DEFAULT now(),
    last_used_at timestamptz
);
CREATE INDEX admin_credentials_admin ON admin_credentials (admin_id);

-- One-time codes from the admin tool for adding a passkey; kept as hashes.
CREATE TABLE admin_enrolments (
    code_hash  bytea       PRIMARY KEY,
    admin_id   bigint      NOT NULL REFERENCES admins (id) ON DELETE CASCADE,
    expires_at timestamptz NOT NULL
);

-- Signed-in admin pages; the cookie's token is kept as a hash.
CREATE TABLE admin_sessions (
    token_hash   bytea       PRIMARY KEY,
    admin_id     bigint      NOT NULL REFERENCES admins (id) ON DELETE CASCADE,
    created_at   timestamptz NOT NULL DEFAULT now(),
    last_seen_at timestamptz NOT NULL DEFAULT now(),
    expires_at   timestamptz NOT NULL
);

-- Everything admins do, and admin sign-ins, from the page or the admin tool.
-- Never updated or deleted by the service.
CREATE TABLE audit_log (
    id       bigserial   PRIMARY KEY,
    at       timestamptz NOT NULL DEFAULT now(),
    admin_id bigint      REFERENCES admins (id),
    actor    text        NOT NULL,          -- "admin:NAME", "cli:USER" or "system"
    action   text        NOT NULL,
    target   text,
    detail   jsonb
);
CREATE INDEX audit_log_at ON audit_log (at DESC);

-- Reports from players: straight from a player (POST /reports), or through
-- the game server they were on, which adds the reported player's recent
-- chat lines the reporter saw. The chat goes after 90 days, closed reports
-- after a year.
CREATE TABLE reports (
    id          bigserial   PRIMARY KEY,
    reporter_id bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    reported_id bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    server_id   bigint      REFERENCES servers (id) ON DELETE SET NULL,
    category    text        NOT NULL CHECK (category IN ('cheating', 'chat', 'name', 'griefing', 'other')),
    details     text        NOT NULL DEFAULT '' CHECK (length(details) <= 500),
    chat        jsonb,
    created_at  timestamptz NOT NULL DEFAULT now(),
    status      text        NOT NULL DEFAULT 'open' CHECK (status IN ('open', 'actioned', 'dismissed')),
    handled_by  bigint      REFERENCES admins (id),
    handled_at  timestamptz,
    note        text        CHECK (length(note) <= 500),
    CHECK (reporter_id <> reported_id)
);
CREATE INDEX reports_open ON reports (created_at) WHERE status = 'open';
CREATE INDEX reports_reported ON reports (reported_id, created_at DESC);
CREATE INDEX reports_reporter ON reports (reporter_id, created_at DESC);

-- Mutes (no chat anywhere: game servers and friends chat) and bans (no
-- signing in, join tickets or friends). In force until ends_at (null: until
-- lifted) unless lifted.
CREATE TABLE sanctions (
    id         bigserial   PRIMARY KEY,
    account_id bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    kind       text        NOT NULL CHECK (kind IN ('mute', 'ban')),
    reason     text        NOT NULL CHECK (length(reason) BETWEEN 1 AND 300),
    created_at timestamptz NOT NULL DEFAULT now(),
    ends_at    timestamptz,
    created_by bigint      REFERENCES admins (id),
    report_id  bigint      REFERENCES reports (id) ON DELETE SET NULL,
    lifted_at  timestamptz,
    lifted_by  bigint      REFERENCES admins (id),
    CHECK (ends_at IS NULL OR ends_at > created_at)
);
CREATE INDEX sanctions_live ON sanctions (account_id) WHERE lifted_at IS NULL;
