-- 0012_developer_tokens
--
-- Long-lived credentials a publisher hands to a program: a script, or an AI assistant.
--
-- A session is an email, a password and an access token that lasts minutes, which is right for a
-- person and useless to a tool. A developer token is the opposite trade: it lasts for months, so
-- it carries less than its account does. What it may do is `scopes`, and where is the set of
-- games below.
CREATE TABLE developer_tokens (
    id           uuid        PRIMARY KEY DEFAULT gen_random_uuid(),
    user_id      uuid        NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    name         text        NOT NULL,
    -- Of the whole secret, prefix included. The secret itself is shown once and never stored.
    token_hash   char(64)    NOT NULL UNIQUE,
    -- The first characters of the secret, enough to tell which file holds which token.
    hint         text        NOT NULL,
    scopes       text[]      NOT NULL,
    -- A flag and not "no rows below": a token whose only game was deleted must not widen to all.
    all_games    boolean     NOT NULL,
    created_at   timestamptz NOT NULL DEFAULT now(),
    expires_at   timestamptz NOT NULL,
    last_used_at timestamptz,
    revoked_at   timestamptz,

    CONSTRAINT developer_tokens_name_length CHECK (char_length(name) BETWEEN 1 AND 100),
    CONSTRAINT developer_tokens_hash_format CHECK (token_hash ~ '^[0-9a-f]{64}$'),
    CONSTRAINT developer_tokens_scopes_present CHECK (cardinality(scopes) > 0)
);

CREATE INDEX developer_tokens_user_idx ON developer_tokens (user_id);

CREATE TABLE developer_token_games (
    token_id uuid NOT NULL REFERENCES developer_tokens(id) ON DELETE CASCADE,
    game_id  uuid NOT NULL REFERENCES games(id) ON DELETE CASCADE,
    PRIMARY KEY (token_id, game_id)
);

CREATE INDEX developer_token_games_game_idx ON developer_token_games (game_id);
