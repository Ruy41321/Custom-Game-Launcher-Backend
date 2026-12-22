-- 0010_publisher_profiles
--
-- What a product is, and who publishes it.
--
-- Everything already published stays a game. Explore shows games unless a client asks for more,
-- so a launcher that predates this column keeps showing what it always showed.
CREATE TYPE game_category AS ENUM ('game', 'other');

ALTER TABLE games ADD COLUMN category game_category NOT NULL DEFAULT 'game';

-- A table of its own rather than columns on `users`: most accounts never publish, and erasing an
-- account can then delete the row instead of remembering which columns were personal.
CREATE TABLE publisher_profiles (
    user_id            uuid        PRIMARY KEY REFERENCES users(id) ON DELETE CASCADE,
    bio                text        NOT NULL DEFAULT '',
    -- Same store and same key shape as game artwork, images only.
    avatar_storage_key text,
    updated_at         timestamptz NOT NULL DEFAULT now(),

    CONSTRAINT publisher_profiles_bio_length CHECK (char_length(bio) <= 300),
    CONSTRAINT publisher_profiles_avatar_key_shape
        CHECK (avatar_storage_key ~ '^[0-9a-f]{2}/[0-9a-f]{2}/[0-9a-f]{64}\.(png|jpg|webp)$')
);

-- Asked before an image file is deleted: is anybody still using it?
CREATE INDEX publisher_profiles_avatar_idx ON publisher_profiles (avatar_storage_key)
    WHERE avatar_storage_key IS NOT NULL;

-- A publisher's products, and the list of publishers that is grouped from them.
CREATE INDEX games_publisher_visibility_idx ON games (publisher_user_id, visibility);
