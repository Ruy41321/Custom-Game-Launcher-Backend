-- 0011_tags_and_featured
--
-- What kind of game it is, and which games the operator puts forward.

-- Names from a fixed list the server owns (src/domain/GameTag.cpp), kept as text rather than an
-- enum: adding a tag is then a change to that list and not a migration. The list is what refuses
-- an unknown name; the constraint only keeps the count.
ALTER TABLE games
    ADD COLUMN tags text[] NOT NULL DEFAULT '{}',
    ADD CONSTRAINT games_tags_count CHECK (cardinality(tags) <= 10);

CREATE INDEX games_tags_idx ON games USING gin (tags);

-- When it was put forward, which is also the order they are shown in: the latest choice first.
ALTER TABLE games ADD COLUMN featured_at timestamptz;

CREATE INDEX games_featured_idx ON games (featured_at DESC) WHERE featured_at IS NOT NULL;
