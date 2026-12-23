-- Accounts and signing in (Phase 9 milestone 3).
-- Tokens and codes are stored only as SHA-256 hashes: a copy of the
-- database is not a copy of anyone's session.

CREATE TABLE accounts (
    id            bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    display_name  text        NOT NULL,
    name_key      text        NOT NULL UNIQUE,  -- the name with look-alikes folded: no two may match
    created_at    timestamptz NOT NULL DEFAULT now(),
    disabled      boolean     NOT NULL DEFAULT false
);

-- One row per provider account linked to an account.
CREATE TABLE identities (
    provider    text        NOT NULL,
    subject     text        NOT NULL,           -- the provider's stable id for the person
    account_id  bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    created_at  timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (provider, subject)
);

-- A sign-in waiting for the provider to send the browser back.
CREATE TABLE pending_sign_ins (
    provider_state  text        PRIMARY KEY,    -- our state value, sent to the provider
    provider        text        NOT NULL,
    provider_pkce   text,                       -- our PKCE verifier with the provider, where it takes one
    client_state    text        NOT NULL,       -- the game client's state, sent back to it
    code_challenge  text        NOT NULL,       -- the game client's PKCE challenge (S256)
    redirect_uri    text        NOT NULL,       -- the game client's loopback address
    expires_at      timestamptz NOT NULL
);

-- One-time codes handed to the game client through its loopback address.
CREATE TABLE sign_in_codes (
    code_hash       bytea       PRIMARY KEY,
    account_id      bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    code_challenge  text        NOT NULL,
    redirect_uri    text        NOT NULL,
    expires_at      timestamptz NOT NULL,
    used_at         timestamptz,
    family          uuid                         -- the tokens it was exchanged for (revoked if it comes back)
);

-- Refresh tokens. Each use replaces the token with a new one in the same
-- family; a used token coming back means it was copied, and the whole
-- family is revoked.
CREATE TABLE refresh_tokens (
    token_hash  bytea       PRIMARY KEY,
    family      uuid        NOT NULL,
    account_id  bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    expires_at  timestamptz NOT NULL,
    used_at     timestamptz,
    revoked_at  timestamptz
);
CREATE INDEX refresh_tokens_family ON refresh_tokens (family);

CREATE TABLE access_tokens (
    token_hash  bytea       PRIMARY KEY,
    family      uuid        NOT NULL,
    account_id  bigint      NOT NULL REFERENCES accounts (id) ON DELETE CASCADE,
    expires_at  timestamptz NOT NULL
);
CREATE INDEX access_tokens_family ON access_tokens (family);
