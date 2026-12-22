-- 0009_android_builds
--
-- A build may target Android: one signed APK, installed by the system rather than unpacked by
-- the launcher.
--
-- `ALTER TYPE ... ADD VALUE` may run in the migration runner's transaction, but the value cannot
-- be *used* until that transaction commits. No statement below names it: that details exist only
-- for Android builds is enforced by the one statement that writes them.
ALTER TYPE build_platform ADD VALUE IF NOT EXISTS 'android';

-- The exclusion constraints below compare uuid and text for inequality, which GiST cannot do
-- without this. It is a trusted extension, so the database owner may create it.
CREATE EXTENSION IF NOT EXISTS btree_gist;

-- What Android identifies an application by. A table of its own rather than columns on `builds`,
-- so that a desktop build cannot carry half of an answer to a question it was never asked, and
-- so that the canonical manifest, which existing clients hash, does not change.
--
-- `game_id` is reachable through the build and repeated here on purpose: a constraint cannot
-- look through a join, and the two rules worth guaranteeing are about games.
CREATE TABLE android_build_details (
    build_id      uuid    PRIMARY KEY REFERENCES builds(id) ON DELETE CASCADE,
    game_id       uuid    NOT NULL REFERENCES games(id) ON DELETE CASCADE,
    package_name  text    NOT NULL,
    version_code  bigint  NOT NULL,
    min_sdk       integer NOT NULL,
    target_sdk    integer NOT NULL,
    -- SHA-256 of the signing certificate. Android refuses an update signed by anybody else.
    signer_sha256 text    NOT NULL,

    CONSTRAINT android_build_details_package_format
        CHECK (length(package_name) <= 255
               AND package_name ~ '^[a-zA-Z][a-zA-Z0-9_]*([.][a-zA-Z][a-zA-Z0-9_]*)+$'),
    CONSTRAINT android_build_details_version_code_range
        CHECK (version_code BETWEEN 1 AND 2100000000),
    CONSTRAINT android_build_details_sdk_range
        CHECK (min_sdk BETWEEN 1 AND 10000 AND target_sdk BETWEEN min_sdk AND 10000),
    CONSTRAINT android_build_details_signer_format
        CHECK (signer_sha256 ~ '^[0-9a-f]{64}$'),

    -- A package belongs to one game: two games sharing one would overwrite each other on a
    -- phone. Deleting every build that used a package frees it again.
    CONSTRAINT android_build_details_package_owner
        EXCLUDE USING gist (package_name WITH =, game_id WITH <>),
    -- And a game keeps one package and one signer, or an installed copy could never be updated.
    CONSTRAINT android_build_details_one_package
        EXCLUDE USING gist (game_id WITH =, package_name WITH <>),
    CONSTRAINT android_build_details_one_signer
        EXCLUDE USING gist (game_id WITH =, signer_sha256 WITH <>)
);
