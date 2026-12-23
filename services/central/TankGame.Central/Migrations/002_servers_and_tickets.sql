-- Phase 9 milestone 4: game servers and the keys that sign join tickets.

-- A game server, named by its access key (the Ed25519 identity it also
-- proves itself to players with). It applies with the key, an account claims
-- it, an admin approves it, and then it proves it controls its address.
CREATE TABLE servers (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    public_key bytea NOT NULL UNIQUE CHECK (length(public_key) = 32),
    owner_account_id bigint REFERENCES accounts (id),
    name text NOT NULL,
    host text NOT NULL,                      -- as applied: an IPv4 address or a host name
    port integer NOT NULL CHECK (port BETWEEN 1 AND 65535),
    status text NOT NULL DEFAULT 'unclaimed'
        CHECK (status IN ('unclaimed', 'pending', 'approved', 'refused', 'revoked')),
    official boolean NOT NULL DEFAULT false,
    claim_code_hash bytea UNIQUE,
    claim_expires_at timestamptz,
    verified_address inet,                   -- proved by the address check; players are sent here
    verified_at timestamptz,
    last_request_ms bigint NOT NULL DEFAULT 0, -- signed requests must come in increasing time order
    heartbeat jsonb,
    heartbeat_at timestamptz,
    created_at timestamptz NOT NULL DEFAULT now(),
    decided_at timestamptz
);
CREATE INDEX servers_by_address ON servers (verified_address, port) WHERE status = 'approved';

-- Ed25519 keys that sign join tickets. The newest unretired one signs; game
-- servers fetch the public halves, retired ones a while longer.
CREATE TABLE ticket_keys (
    id integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    public_key bytea NOT NULL CHECK (length(public_key) = 32),
    secret_key bytea NOT NULL CHECK (length(secret_key) = 32),
    created_at timestamptz NOT NULL DEFAULT now(),
    retired_at timestamptz
);
