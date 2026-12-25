-- 0013_build_replacement
--
-- A version holds one build per platform and architecture, so replacing one meant deleting it and
-- uploading another, with nothing to download in between. A replacement is a second row that
-- names the build it will take the place of, and takes it only when its upload is finished.

-- SET NULL: when the old build is deleted by hand meanwhile, the replacement becomes an ordinary
-- unfinished build and its upload is not lost.
ALTER TABLE builds ADD COLUMN replaces_build_id uuid REFERENCES builds(id) ON DELETE SET NULL;

ALTER TABLE builds DROP CONSTRAINT builds_game_version_id_platform_architecture_key;

CREATE UNIQUE INDEX builds_version_target_unique
    ON builds (game_version_id, platform, architecture) WHERE replaces_build_id IS NULL;

-- One replacement in flight per build. Asking again resumes it.
CREATE UNIQUE INDEX builds_replacement_unique
    ON builds (replaces_build_id) WHERE replaces_build_id IS NOT NULL;

-- A finished build stands for itself.
ALTER TABLE builds ADD CONSTRAINT builds_replacement_is_unfinished
    CHECK (replaces_build_id IS NULL OR status <> 'ready');
