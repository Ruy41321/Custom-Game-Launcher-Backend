#include "repositories/postgres/PgCatalogRepositories.h"

#include <json/json.h>

#include <sstream>
#include <utility>

#include "repositories/postgres/PgSupport.h"

namespace launcher::repositories::postgres {
namespace {

using common::ErrorCode;
using common::Result;

constexpr const char* GAME_COLUMNS = R"(
    g.id, g.slug, g.title, g.summary, g.description, g.publisher_user_id,
    u.display_name AS publisher_display_name,
    COALESCE(to_char(g.release_date, 'YYYY-MM-DD'), '') AS release_date,
    g.visibility::text AS visibility, g.category::text AS category,
    array_to_string(g.tags, ',') AS tags, (g.featured_at IS NOT NULL) AS featured,
    to_char(g.created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS created_at,
    to_char(g.updated_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS updated_at,
    -- A correlated subquery rather than a join, so that every existing query picks the cover
    -- up by including these columns, including the two that select from a CTE. A game has at
    -- most one cover (game_media_single_kind_unique), so this cannot multiply rows either way.
    COALESCE((SELECT m.storage_key FROM game_media m
              WHERE m.game_id = g.id AND m.kind = 'cover'), '') AS cover_storage_key,
    COALESCE((SELECT string_agg(DISTINCT pb.platform::text, ',')
              FROM builds pb JOIN game_versions pv ON pv.id = pb.game_version_id
              WHERE pv.game_id = g.id AND pv.published_at IS NOT NULL
                AND pb.status = 'ready'), '') AS platforms
)";

constexpr const char* VERSION_COLUMNS = R"(
    id, game_id, semver, version_major, version_minor, version_patch,
    stage::text AS stage, release_notes,
    COALESCE(to_char(published_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"'), '')
        AS published_at,
    to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS created_at
)";

constexpr const char* BUILD_COLUMNS = R"(
    id, game_version_id, name, platform::text AS platform, architecture::text AS architecture,
    status::text AS status, COALESCE(manifest_sha256, '') AS manifest_sha256,
    total_size_bytes, file_count,
    COALESCE(entrypoint_relative_path, '') AS entrypoint_relative_path, default_launch_args,
    to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS created_at,
    COALESCE(to_char(ready_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"'), '') AS ready_at,
    COALESCE(replaces_build_id::text, '') AS replaces_build_id
)";

/// Appended to BUILD_COLUMNS only by the queries that read finished builds. `finalize` cannot
/// use it: a statement does not see the rows its own CTE inserts.
constexpr const char* ANDROID_COLUMN = R"(,
    COALESCE((SELECT json_build_object('packageName', d.package_name,
                                       'versionCode', d.version_code,
                                       'minSdk', d.min_sdk,
                                       'targetSdk', d.target_sdk,
                                       'signerSha256', d.signer_sha256)::text
              FROM android_build_details d WHERE d.build_id = builds.id), '') AS android
)";

constexpr const char* MEDIA_COLUMNS = R"(
    m.id, m.game_id, m.kind::text AS kind, m.storage_key, m.sha256, m.content_type,
    m.size_bytes, m.alt_text, m.sort_order,
    to_char(m.created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS created_at
)";

domain::GameMedia mapMedia(const drogon::orm::Row& row) {
    domain::GameMedia media;
    media.id = row["id"].as<std::string>();
    media.gameId = row["game_id"].as<std::string>();
    media.kind = domain::parseMediaKind(row["kind"].as<std::string>())
                     .value_or(domain::MediaKind::Screenshot);
    media.storageKey = row["storage_key"].as<std::string>();
    media.sha256 = row["sha256"].as<std::string>();
    media.contentType = row["content_type"].as<std::string>();
    media.sizeBytes = row["size_bytes"].as<int64_t>();
    media.altText = row["alt_text"].as<std::string>();
    media.sortOrder = row["sort_order"].as<int>();
    media.createdAt = row["created_at"].as<std::string>();
    return media;
}

constexpr const char* PATCH_NOTE_COLUMNS = R"(
    n.id, n.game_id, COALESCE(n.game_version_id::text, '') AS game_version_id,
    n.title, n.body_markdown,
    COALESCE(n.author_user_id::text, '') AS author_user_id,
    COALESCE(a.display_name, '') AS author_display_name,
    COALESCE(to_char(n.published_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"'), '')
        AS published_at,
    to_char(n.created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS created_at,
    to_char(n.updated_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS updated_at
)";

/// The author is a LEFT JOIN because author_user_id is ON DELETE SET NULL: a devlog outlives
/// the account that wrote it, and a note whose author has gone is still worth reading.
constexpr const char* PATCH_NOTE_SOURCE =
    " FROM patch_notes n LEFT JOIN users a ON a.id = n.author_user_id ";

domain::PatchNote mapPatchNote(const drogon::orm::Row& row) {
    domain::PatchNote note;
    note.id = row["id"].as<std::string>();
    note.gameId = row["game_id"].as<std::string>();
    note.gameVersionId = row["game_version_id"].as<std::string>();
    note.title = row["title"].as<std::string>();
    note.bodyMarkdown = row["body_markdown"].as<std::string>();
    note.authorUserId = row["author_user_id"].as<std::string>();
    note.authorDisplayName = row["author_display_name"].as<std::string>();
    note.publishedAt = row["published_at"].as<std::string>();
    note.createdAt = row["created_at"].as<std::string>();
    note.updatedAt = row["updated_at"].as<std::string>();
    return note;
}

/// Unpacks a `string_agg(..., ',')`. Safe for the things it is used on: storage keys, which
/// MediaStore mints as `ab/cd/<64 hex>.<ext>`, platform names, and tags from the fixed list. None
/// can hold a comma.
std::vector<std::string> splitCommaList(const std::string& packed) {
    std::vector<std::string> items;
    std::istringstream stream(packed);
    std::string item;
    while (std::getline(stream, item, ',')) {
        if (!item.empty()) {
            items.push_back(item);
        }
    }
    return items;
}

std::string joinCommaList(const std::vector<std::string>& items) {
    std::string packed;
    for (const auto& item : items) {
        packed += packed.empty() ? item : "," + item;
    }
    return packed;
}

std::optional<domain::AndroidPackage> parseAndroidPackage(const std::string& text) {
    Json::Value json;
    std::istringstream stream(text);
    if (text.empty() || !Json::parseFromStream(Json::CharReaderBuilder{}, stream, &json, nullptr)) {
        return std::nullopt;
    }

    domain::AndroidPackage package;
    package.packageName = json["packageName"].asString();
    package.versionCode = json["versionCode"].asInt64();
    package.minSdk = json["minSdk"].asInt();
    package.targetSdk = json["targetSdk"].asInt();
    package.signerSha256 = json["signerSha256"].asString();
    return package;
}

domain::Game mapGame(const drogon::orm::Row& row) {
    domain::Game game;
    game.id = row["id"].as<std::string>();
    game.slug = row["slug"].as<std::string>();
    game.title = row["title"].as<std::string>();
    game.summary = row["summary"].as<std::string>();
    game.description = row["description"].as<std::string>();
    game.publisherUserId = row["publisher_user_id"].as<std::string>();
    game.publisherDisplayName = row["publisher_display_name"].as<std::string>();
    game.releaseDate = row["release_date"].as<std::string>();
    game.visibility = domain::parseGameVisibility(row["visibility"].as<std::string>())
                          .value_or(domain::GameVisibility::Draft);
    game.category = domain::parseGameCategory(row["category"].as<std::string>())
                        .value_or(domain::GameCategory::Game);
    game.createdAt = row["created_at"].as<std::string>();
    game.updatedAt = row["updated_at"].as<std::string>();
    game.coverStorageKey = row["cover_storage_key"].as<std::string>();
    for (const auto& name : splitCommaList(row["platforms"].as<std::string>())) {
        if (const auto platform = domain::parseBuildPlatform(name); platform.has_value()) {
            game.platforms.push_back(*platform);
        }
    }
    game.tags = splitCommaList(row["tags"].as<std::string>());
    game.featured = row["featured"].as<bool>();
    return game;
}

domain::GameVersion mapVersion(const drogon::orm::Row& row) {
    domain::GameVersion version;
    version.id = row["id"].as<std::string>();
    version.gameId = row["game_id"].as<std::string>();
    version.semver = row["semver"].as<std::string>();
    version.versionMajor = row["version_major"].as<int>();
    version.versionMinor = row["version_minor"].as<int>();
    version.versionPatch = row["version_patch"].as<int>();
    version.stage = domain::parseBuildStage(row["stage"].as<std::string>())
                        .value_or(domain::BuildStage::Release);
    version.releaseNotes = row["release_notes"].as<std::string>();
    version.publishedAt = row["published_at"].as<std::string>();
    version.createdAt = row["created_at"].as<std::string>();
    return version;
}

domain::Build mapBuild(const drogon::orm::Row& row) {
    domain::Build build;
    build.id = row["id"].as<std::string>();
    build.gameVersionId = row["game_version_id"].as<std::string>();
    build.name = row["name"].as<std::string>();
    build.platform = domain::parseBuildPlatform(row["platform"].as<std::string>())
                         .value_or(domain::BuildPlatform::Windows);
    build.architecture = domain::parseBuildArchitecture(row["architecture"].as<std::string>())
                             .value_or(domain::BuildArchitecture::X64);
    build.status = domain::parseBuildStatus(row["status"].as<std::string>())
                       .value_or(domain::BuildStatus::Uploading);
    build.manifestSha256 = row["manifest_sha256"].as<std::string>();
    build.totalSizeBytes = row["total_size_bytes"].as<int64_t>();
    build.fileCount = row["file_count"].as<int32_t>();
    build.entrypointRelativePath = row["entrypoint_relative_path"].as<std::string>();
    build.defaultLaunchArgs = row["default_launch_args"].as<std::string>();
    build.createdAt = row["created_at"].as<std::string>();
    build.readyAt = row["ready_at"].as<std::string>();
    build.replacesBuildId = row["replaces_build_id"].as<std::string>();
    return build;
}

const char* orderByFor(GameSort sort) {
    switch (sort) {
    case GameSort::Title:
        return " ORDER BY lower(g.title) ASC, g.created_at DESC, g.id ";
    case GameSort::RecentlyAdded:
        return " ORDER BY g.created_at DESC, g.id ";
    case GameSort::Popular:
        // People and not downloads: every update is a download too, and a game would climb by
        // being updated often. The publisher's own are left out for the same reason.
        return " ORDER BY (SELECT count(DISTINCT e.user_id) FROM download_events e"
               " WHERE e.game_id = g.id AND e.user_id <> g.publisher_user_id) DESC,"
               " g.release_date DESC NULLS LAST, g.created_at DESC, g.id ";
    case GameSort::ReleaseDate:
        break;
    }
    return " ORDER BY g.release_date DESC NULLS LAST, g.created_at DESC, g.id ";
}

} // namespace

// ---------------------------------------------------------------------------
// Games
// ---------------------------------------------------------------------------

PgGameRepository::PgGameRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<std::optional<domain::Game>> PgGameRepository::findById(std::string id) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + GAME_COLUMNS +
            " FROM games g JOIN users u ON u.id = g.publisher_user_id WHERE g.id = $1::uuid",
        id);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapGame(rows[0]);
}

drogon::Task<std::optional<domain::Game>> PgGameRepository::findBySlug(std::string slug) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + GAME_COLUMNS +
            " FROM games g JOIN users u ON u.id = g.publisher_user_id WHERE g.slug = $1",
        slug);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapGame(rows[0]);
}

drogon::Task<Result<domain::Game>> PgGameRepository::create(domain::NewGame game) const {
    // The publisher's display name comes from a join, which INSERT ... RETURNING cannot do,
    // so the insert feeds a CTE that the outer query joins as usual.
    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH inserted AS (
                INSERT INTO games
                    (slug, title, summary, description, publisher_user_id, release_date, visibility,
                     category, tags)
                VALUES ($1, $2, $3, $4, $5::uuid, NULLIF($6, '')::date, $7::game_visibility,
                        $8::game_category, string_to_array($9, ','))
                ON CONFLICT (slug) DO NOTHING
                RETURNING *
            ), granted AS (
                INSERT INTO developer_token_games (token_id, game_id)
                SELECT NULLIF($10, '')::uuid, id FROM inserted WHERE $10 <> ''
            ), )") +
            auditArm("inserted", 11) + " SELECT " + GAME_COLUMNS +
            " FROM inserted g JOIN users u ON u.id = g.publisher_user_id",
        game.slug,
        game.title,
        game.summary,
        game.description,
        game.publisherUserId,
        game.releaseDate,
        std::string(domain::toString(game.visibility)),
        std::string(domain::toString(game.category)),
        joinCommaList(game.tags),
        game.grantToTokenId,
        auditParameter(game.audit));

    if (rows.empty()) {
        co_return Result<domain::Game>::failure(ErrorCode::Conflict,
                                                "a game with that slug already exists");
    }
    co_return Result<domain::Game>::success(mapGame(rows[0]));
}

drogon::Task<std::optional<domain::Game>>
PgGameRepository::update(std::string id, domain::GameUpdate changes) const {
    std::optional<std::string> visibility;
    if (changes.visibility.has_value()) {
        visibility = domain::toString(*changes.visibility);
    }
    std::optional<std::string> category;
    if (changes.category.has_value()) {
        category = domain::toString(*changes.category);
    }
    std::optional<std::string> tags;
    if (changes.tags.has_value()) {
        tags = joinCommaList(*changes.tags);
    }

    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH updated AS (
                UPDATE games SET
                    title = COALESCE($2, title),
                    summary = COALESCE($3, summary),
                    description = COALESCE($4, description),
                    release_date = CASE WHEN $5::text IS NULL THEN release_date
                                        WHEN $5 = '' THEN NULL
                                        ELSE $5::date END,
                    visibility = COALESCE($6::game_visibility, visibility),
                    category = COALESCE($7::game_category, category),
                    tags = COALESCE(string_to_array($8, ','), tags)
                WHERE id = $1::uuid
                RETURNING *
            ), )") +
            auditArm("updated", 9) + " SELECT " + GAME_COLUMNS +
            " FROM updated g JOIN users u ON u.id = g.publisher_user_id",
        id,
        changes.title,
        changes.summary,
        changes.description,
        changes.releaseDate,
        visibility,
        category,
        tags,
        auditParameter(changes.audit));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapGame(rows[0]);
}

drogon::Task<GamePage> PgGameRepository::search(GameQuery query) const {
    // `includeUnpublished` widens the result to drafts; every caller that sets it has already
    // narrowed the query to one publisher, which the service layer enforces.
    constexpr const char* FILTER = R"(
        WHERE (g.visibility = 'public' OR $1::boolean)
          AND ($2::text IS NULL OR g.publisher_user_id = $2::uuid)
          AND ($3::text IS NULL OR g.title ILIKE '%' || $3 || '%')
          AND ($4::text IS NULL OR EXISTS (
                SELECT 1 FROM builds b JOIN game_versions v ON v.id = b.game_version_id
                WHERE v.game_id = g.id AND v.published_at IS NOT NULL
                  AND b.status = 'ready' AND b.platform = $4::build_platform))
          AND ($5::text IS NULL OR g.category = $5::game_category)
          AND g.tags @> string_to_array($6, ',')
          AND (NOT $7::boolean OR g.featured_at IS NOT NULL)
          AND ($8::jsonb IS NULL OR g.id IN (
                SELECT t.value::uuid FROM jsonb_array_elements_text($8::jsonb) AS t(value)))
    )";

    const std::optional<std::string> publisher =
        query.publisherUserId.empty() ? std::nullopt : std::optional{query.publisherUserId};
    const std::optional<std::string> search =
        query.search.empty() ? std::nullopt : std::optional{query.search};
    std::optional<std::string> platform;
    if (query.platform.has_value()) {
        platform = domain::toString(*query.platform);
    }
    std::optional<std::string> category;
    if (query.category.has_value()) {
        category = domain::toString(*query.category);
    }
    const auto tags = joinCommaList(query.tags);
    std::optional<std::string> gameIds;
    if (query.gameIds.has_value()) {
        gameIds = jsonArrayParameter(*query.gameIds);
    }

    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + GAME_COLUMNS +
            " FROM games g JOIN users u ON u.id = g.publisher_user_id " + FILTER +
            (query.onlyFeatured ? " ORDER BY g.featured_at DESC, g.id " : orderByFor(query.sort)) +
            " LIMIT $9 OFFSET $10",
        query.includeUnpublished,
        publisher,
        search,
        platform,
        category,
        tags,
        query.onlyFeatured,
        gameIds,
        number(query.limit),
        number(query.offset));

    // A second statement rather than a window function: `count(*) OVER ()` reports zero for a
    // page past the end of the result, which would make the client's page count wrong exactly
    // when it needs it.
    const auto totals = co_await database_->execSqlCoro(
        std::string("SELECT count(*) AS total FROM games g ") + FILTER,
        query.includeUnpublished,
        publisher,
        search,
        platform,
        category,
        tags,
        query.onlyFeatured,
        gameIds);

    GamePage page;
    page.total = totals.empty() ? 0 : totals[0]["total"].as<int64_t>();
    page.items.reserve(rows.size());
    for (const auto& row : rows) {
        page.items.push_back(mapGame(row));
    }
    co_return page;
}

drogon::Task<>
PgGameRepository::setFeatured(std::string id, bool featured, domain::NewAuditEntry audit) const {
    co_await database_->execSqlCoro(R"(
            WITH changed AS (
                UPDATE games SET featured_at = CASE WHEN $2::boolean THEN now() END
                WHERE id = $1::uuid AND (featured_at IS NOT NULL) <> $2::boolean
                RETURNING id
            )
            INSERT INTO audit_log (actor_user_id, action, entity_type, entity_id, metadata)
            SELECT $3::uuid, $4, $5, id::text, $6::jsonb FROM changed
        )",
                                    id,
                                    featured,
                                    audit.actorUserId,
                                    audit.action,
                                    audit.entityType,
                                    auditMetadataJson(audit.metadata));
    co_return;
}

drogon::Task<std::optional<RemovedGame>>
PgGameRepository::remove(std::string id, std::optional<domain::NewAuditEntry> audit) const {
    // `doomed` reads the pre-command snapshot, which is what makes it see the artwork rows the
    // DELETE is about to cascade away — a statement's sub-queries never observe one another's
    // effects. Reading them afterwards would find nothing, and reading them in a separate
    // statement first would open a window in which a new picture could be uploaded and then
    // have its file deleted from under it.
    const auto rows = co_await database_->execSqlCoro(std::string(R"(
            WITH doomed AS (
                SELECT storage_key FROM game_media WHERE game_id = $1::uuid
            ),
            deleted AS (
                DELETE FROM games WHERE id = $1::uuid RETURNING id
            ), )") + auditArm("deleted", 2) + R"(
            SELECT (SELECT count(*) FROM deleted) AS removed,
                   COALESCE((SELECT string_agg(storage_key, ',') FROM doomed), '') AS media_keys
        )",
                                                      id,
                                                      auditParameter(audit));

    if (rows.empty() || rows[0]["removed"].as<int64_t>() == 0) {
        co_return std::nullopt;
    }

    RemovedGame removed;
    removed.mediaStorageKeys = splitCommaList(rows[0]["media_keys"].as<std::string>());
    co_return removed;
}

// ---------------------------------------------------------------------------
// Versions
// ---------------------------------------------------------------------------

PgGameVersionRepository::PgGameVersionRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<Result<domain::GameVersion>>
PgGameVersionRepository::create(domain::NewGameVersion version) const {
    const auto rows = co_await database_->execSqlCoro(std::string(R"(
            WITH inserted AS (INSERT INTO game_versions
                (game_id, semver, version_major, version_minor, version_patch,
                 stage, release_notes, published_at)
            VALUES ($1::uuid, $2, $3, $4, $5, $6::build_stage, $7,
                    CASE WHEN $8::boolean THEN now() ELSE NULL END)
            ON CONFLICT (game_id, semver) DO NOTHING
            RETURNING *), )") + auditArm("inserted", 9) + "SELECT " +
                                                          VERSION_COLUMNS + " FROM inserted",
                                                      version.gameId,
                                                      version.version.text,
                                                      number(version.version.major),
                                                      number(version.version.minor),
                                                      number(version.version.patch),
                                                      std::string(domain::toString(version.stage)),
                                                      version.releaseNotes,
                                                      version.publish,
                                                      auditParameter(version.audit));

    if (rows.empty()) {
        co_return Result<domain::GameVersion>::failure(
            ErrorCode::Conflict, "this game already has a version " + version.version.text);
    }
    co_return Result<domain::GameVersion>::success(mapVersion(rows[0]));
}

drogon::Task<std::optional<domain::GameVersion>>
PgGameVersionRepository::findById(std::string id) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + VERSION_COLUMNS + " FROM game_versions WHERE id = $1::uuid", id);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapVersion(rows[0]);
}

drogon::Task<std::vector<domain::GameVersion>>
PgGameVersionRepository::listForGame(std::string gameId, bool includeUnpublished) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + VERSION_COLUMNS +
            " FROM game_versions"
            " WHERE game_id = $1::uuid AND (published_at IS NOT NULL OR $2::boolean)"
            " ORDER BY version_major DESC, version_minor DESC, version_patch DESC,"
            "          created_at DESC",
        gameId,
        includeUnpublished);

    std::vector<domain::GameVersion> versions;
    versions.reserve(rows.size());
    for (const auto& row : rows) {
        versions.push_back(mapVersion(row));
    }
    co_return versions;
}

drogon::Task<std::optional<domain::GameVersion>>
PgGameVersionRepository::update(std::string id, domain::GameVersionUpdate changes) const {
    std::optional<std::string> stage;
    if (changes.stage.has_value()) {
        stage = domain::toString(*changes.stage);
    }

    // Three states for `published_at`, not two: absent leaves it alone, true publishes and
    // COALESCE keeps the original timestamp so that republishing cannot move the date a
    // release went out, and false withdraws.
    const auto rows = co_await database_->execSqlCoro(std::string(R"(
            WITH updated AS (
                UPDATE game_versions SET
                    stage = COALESCE($2::build_stage, stage),
                    release_notes = COALESCE($3, release_notes),
                    published_at = CASE WHEN $4::boolean IS NULL THEN published_at
                                        WHEN $4::boolean THEN COALESCE(published_at, now())
                                        ELSE NULL END
                WHERE id = $1::uuid
                RETURNING *
            ), )") + auditArm("updated", 5) + "SELECT " + VERSION_COLUMNS +
                                                          " FROM updated",
                                                      id,
                                                      stage,
                                                      changes.releaseNotes,
                                                      changes.published,
                                                      auditParameter(changes.audit));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapVersion(rows[0]);
}

drogon::Task<bool>
PgGameVersionRepository::remove(std::string id, std::optional<domain::NewAuditEntry> audit) const {
    const auto rows = co_await database_->execSqlCoro(
        "WITH deleted AS (DELETE FROM game_versions WHERE id = $1::uuid RETURNING id), " +
            auditArm("deleted", 2) + "SELECT id FROM deleted",
        id,
        auditParameter(audit));

    co_return !rows.empty();
}

// ---------------------------------------------------------------------------
// Builds
// ---------------------------------------------------------------------------

PgBuildRepository::PgBuildRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<Result<domain::Build>> PgBuildRepository::create(domain::NewBuild build) const {
    const auto rows =
        co_await database_->execSqlCoro(std::string(R"(
            WITH inserted AS (
                INSERT INTO builds (game_version_id, name, platform, architecture)
                VALUES ($1::uuid, $2, $3::build_platform, $4::build_architecture)
                ON CONFLICT (game_version_id, platform, architecture)
                    WHERE replaces_build_id IS NULL DO NOTHING
                RETURNING *
            ), )") + auditArm("inserted", 5) +
                                            "SELECT " + BUILD_COLUMNS + " FROM inserted",
                                        build.gameVersionId,
                                        build.name,
                                        std::string(domain::toString(build.platform)),
                                        std::string(domain::toString(build.architecture)),
                                        auditParameter(build.audit));

    if (rows.empty()) {
        co_return Result<domain::Build>::failure(
            ErrorCode::Conflict, "this version already has a build for that platform");
    }
    co_return Result<domain::Build>::success(mapBuild(rows[0]));
}

drogon::Task<Result<domain::Build>>
PgBuildRepository::createReplacement(domain::NewBuild build) const {
    // The row waits beside the build it will replace, outside the index that allows one build per
    // target. A second request for the same target finds the first one's row and goes on with it:
    // its blobs may be on the server already.
    const auto rows =
        co_await database_->execSqlCoro(std::string(R"(
            WITH target AS (
                SELECT id, name FROM builds
                WHERE game_version_id = $1::uuid AND platform = $3::build_platform
                  AND architecture = $4::build_architecture AND status = 'ready'
            ), inserted AS (
                INSERT INTO builds
                    (game_version_id, name, platform, architecture, replaces_build_id)
                SELECT $1::uuid, COALESCE(NULLIF($2, ''), t.name), $3::build_platform,
                       $4::build_architecture, t.id
                FROM target t
                ON CONFLICT (replaces_build_id) WHERE replaces_build_id IS NOT NULL
                DO UPDATE SET name = excluded.name, status = 'uploading'
                RETURNING *
            ), )") + auditArm("inserted", 5) +
                                            "SELECT " + BUILD_COLUMNS + " FROM inserted",
                                        build.gameVersionId,
                                        build.name,
                                        std::string(domain::toString(build.platform)),
                                        std::string(domain::toString(build.architecture)),
                                        auditParameter(build.audit));

    if (rows.empty()) {
        co_return Result<domain::Build>::failure(
            ErrorCode::Conflict, "this version has no finished build for that platform to replace");
    }
    co_return Result<domain::Build>::success(mapBuild(rows[0]));
}

drogon::Task<std::optional<domain::Build>> PgBuildRepository::findById(std::string id) const {
    const auto rows =
        co_await database_->execSqlCoro(std::string("SELECT ") + BUILD_COLUMNS + ANDROID_COLUMN +
                                            " FROM builds WHERE id = $1::uuid",
                                        id);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    auto build = mapBuild(rows[0]);
    build.android = parseAndroidPackage(rows[0]["android"].as<std::string>());
    co_return build;
}

drogon::Task<std::vector<domain::Build>>
PgBuildRepository::listForVersions(std::vector<std::string> versionIds) const {
    std::vector<domain::Build> builds;
    if (versionIds.empty()) {
        co_return builds;
    }

    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + BUILD_COLUMNS + ANDROID_COLUMN +
            " FROM builds"
            " WHERE game_version_id IN ("
            "     SELECT t.value::uuid FROM jsonb_array_elements_text($1::jsonb) AS t(value))"
            " ORDER BY created_at DESC",
        jsonArrayParameter(versionIds));

    builds.reserve(rows.size());
    for (const auto& row : rows) {
        auto build = mapBuild(row);
        build.android = parseAndroidPackage(row["android"].as<std::string>());
        builds.push_back(std::move(build));
    }
    co_return builds;
}

drogon::Task<std::optional<domain::BuildOwnership>>
PgBuildRepository::findOwnership(std::string buildId) const {
    const auto rows = co_await database_->execSqlCoro(
        R"(SELECT b.id AS build_id, b.game_version_id, v.game_id, g.publisher_user_id,
                  g.visibility::text AS visibility, b.status::text AS status,
                  b.platform::text AS platform,
                  v.version_major, v.version_minor, v.version_patch,
                  (v.published_at IS NOT NULL) AS version_published,
                  COALESCE(b.replaces_build_id::text, '') AS replaces_build_id
           FROM builds b
           JOIN game_versions v ON v.id = b.game_version_id
           JOIN games g ON g.id = v.game_id
           WHERE b.id = $1::uuid)",
        buildId);

    if (rows.empty()) {
        co_return std::nullopt;
    }

    domain::BuildOwnership ownership;
    ownership.buildId = rows[0]["build_id"].as<std::string>();
    ownership.gameVersionId = rows[0]["game_version_id"].as<std::string>();
    ownership.gameId = rows[0]["game_id"].as<std::string>();
    ownership.publisherUserId = rows[0]["publisher_user_id"].as<std::string>();
    ownership.visibility = domain::parseGameVisibility(rows[0]["visibility"].as<std::string>())
                               .value_or(domain::GameVisibility::Draft);
    ownership.status = domain::parseBuildStatus(rows[0]["status"].as<std::string>())
                           .value_or(domain::BuildStatus::Uploading);
    ownership.platform = domain::parseBuildPlatform(rows[0]["platform"].as<std::string>())
                             .value_or(domain::BuildPlatform::Windows);
    ownership.versionMajor = rows[0]["version_major"].as<int>();
    ownership.versionMinor = rows[0]["version_minor"].as<int>();
    ownership.versionPatch = rows[0]["version_patch"].as<int>();
    ownership.versionPublished = rows[0]["version_published"].as<bool>();
    ownership.replacesBuildId = rows[0]["replaces_build_id"].as<std::string>();
    co_return ownership;
}

drogon::Task<std::vector<domain::ManifestEntry>>
PgBuildRepository::filesFor(std::string buildId) const {
    const auto rows = co_await database_->execSqlCoro(
        "SELECT bf.relative_path, bf.blob_sha256, bf.is_executable, b.size_bytes "
        "FROM build_files bf JOIN blobs b ON b.sha256 = bf.blob_sha256 "
        "WHERE bf.build_id = $1::uuid ORDER BY bf.relative_path",
        buildId);

    std::vector<domain::ManifestEntry> files;
    files.reserve(rows.size());
    for (const auto& row : rows) {
        domain::ManifestEntry entry;
        entry.relativePath = row["relative_path"].as<std::string>();
        entry.blobSha256 = row["blob_sha256"].as<std::string>();
        entry.sizeBytes = row["size_bytes"].as<int64_t>();
        entry.isExecutable = row["is_executable"].as<bool>();
        files.push_back(std::move(entry));
    }
    co_return files;
}

drogon::Task<std::optional<domain::Build>>
PgBuildRepository::finalize(std::string buildId, FinalizedManifest manifest) const {
    Json::Value files(Json::arrayValue);
    for (const auto& file : manifest.files) {
        Json::Value entry;
        entry["path"] = file.relativePath;
        entry["sha256"] = file.blobSha256;
        entry["executable"] = file.isExecutable;
        files.append(entry);
    }

    std::optional<std::string> android;
    if (manifest.android.has_value()) {
        Json::Value details;
        details["packageName"] = manifest.android->packageName;
        details["versionCode"] = static_cast<Json::Int64>(manifest.android->versionCode);
        details["minSdk"] = manifest.android->minSdk;
        details["targetSdk"] = manifest.android->targetSdk;
        details["signerSha256"] = manifest.android->signerSha256;
        android = toCompactJson(details);
    }

    // One statement, for two reasons. A Drogon transaction commits asynchronously when its
    // object is destroyed, so a build could be reported ready before its rows are durable;
    // and gating the insert on the update's result is what makes a second, concurrent
    // finalize a no-op instead of a duplicate-key error.
    //
    // The Android details go in first and the update waits for them. `ON CONFLICT DO NOTHING`
    // covers the exclusion constraints as well as the key, so a package another game claimed a
    // moment ago leaves this build unfinished instead of ready without its details.
    //
    // A replacement deletes the build it replaces between the two. `updated` reads `removed`, so
    // the old row is out of the unique index before the new one enters it, and `target` holds a
    // lock on the new one, so it cannot be deleted by hand after the old one is gone.
    const auto rows =
        co_await database_->execSqlCoro(std::string(R"(
            WITH target AS (
                SELECT id, game_version_id, replaces_build_id FROM builds
                WHERE id = $1::uuid AND status = 'uploading'
                FOR UPDATE
            ), details AS (
                INSERT INTO android_build_details
                    (build_id, game_id, package_name, version_code, min_sdk, target_sdk,
                     signer_sha256)
                SELECT b.id, v.game_id, $8::jsonb->>'packageName',
                       ($8::jsonb->>'versionCode')::bigint, ($8::jsonb->>'minSdk')::integer,
                       ($8::jsonb->>'targetSdk')::integer, $8::jsonb->>'signerSha256'
                FROM target b JOIN game_versions v ON v.id = b.game_version_id
                WHERE $8::jsonb IS NOT NULL
                ON CONFLICT DO NOTHING
                RETURNING build_id
            ), removed AS (
                DELETE FROM builds old USING target t
                WHERE old.id = t.replaces_build_id
                  AND ($8::jsonb IS NULL OR EXISTS (SELECT 1 FROM details))
                RETURNING old.game_version_id, old.ready_at
            ), updated AS (
                UPDATE builds SET
                    status = 'ready',
                    manifest_sha256 = $2,
                    total_size_bytes = $3,
                    file_count = $4,
                    entrypoint_relative_path = $5,
                    default_launch_args = $6,
                    -- What players are offered is the newest build of any published version.
                    -- One that takes a place there takes its date as well: fixing 1.0 must not
                    -- put it ahead of 1.1.
                    ready_at = COALESCE((SELECT r.ready_at FROM removed r
                                         JOIN game_versions v ON v.id = r.game_version_id
                                         WHERE v.published_at IS NOT NULL), now()),
                    replaces_build_id = NULL
                WHERE id = (SELECT t.id FROM target t
                            WHERE t.replaces_build_id IS NULL OR EXISTS (SELECT 1 FROM removed))
                  AND ($8::jsonb IS NULL OR EXISTS (SELECT 1 FROM details))
                RETURNING *
            ), inserted AS (
                INSERT INTO build_files (build_id, relative_path, blob_sha256, is_executable)
                SELECT u.id, t.entry->>'path', t.entry->>'sha256',
                       (t.entry->>'executable')::boolean
                FROM updated u, jsonb_array_elements($7::jsonb) AS t(entry)
            ), )") + auditArm("updated", 9) +
                                            "SELECT " + BUILD_COLUMNS + " FROM updated",
                                        buildId,
                                        manifest.manifestSha256,
                                        number(manifest.totalSizeBytes),
                                        number(static_cast<int64_t>(manifest.files.size())),
                                        manifest.entrypointRelativePath,
                                        manifest.defaultLaunchArgs,
                                        toCompactJson(files),
                                        android,
                                        auditParameter(manifest.audit));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    auto build = mapBuild(rows[0]);
    build.android = std::move(manifest.android);
    co_return build;
}

drogon::Task<std::vector<domain::AndroidRelease>>
PgBuildRepository::androidReleasesFor(std::string gameId) const {
    const auto rows = co_await database_->execSqlCoro(
        R"(SELECT d.build_id, d.package_name, d.version_code, d.min_sdk, d.target_sdk,
                  d.signer_sha256, v.version_major, v.version_minor, v.version_patch
           FROM android_build_details d
           JOIN builds b ON b.id = d.build_id
           JOIN game_versions v ON v.id = b.game_version_id
           WHERE d.game_id = $1::uuid)",
        gameId);

    std::vector<domain::AndroidRelease> releases;
    releases.reserve(rows.size());
    for (const auto& row : rows) {
        domain::AndroidRelease release;
        release.buildId = row["build_id"].as<std::string>();
        release.package.packageName = row["package_name"].as<std::string>();
        release.package.versionCode = row["version_code"].as<int64_t>();
        release.package.minSdk = row["min_sdk"].as<int32_t>();
        release.package.targetSdk = row["target_sdk"].as<int32_t>();
        release.package.signerSha256 = row["signer_sha256"].as<std::string>();
        release.versionMajor = row["version_major"].as<int>();
        release.versionMinor = row["version_minor"].as<int>();
        release.versionPatch = row["version_patch"].as<int>();
        releases.push_back(std::move(release));
    }
    co_return releases;
}

drogon::Task<std::optional<std::string>>
PgBuildRepository::gameUsingPackage(std::string packageName) const {
    const auto rows = co_await database_->execSqlCoro(
        "SELECT game_id FROM android_build_details WHERE package_name = $1 LIMIT 1", packageName);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return rows[0]["game_id"].as<std::string>();
}

drogon::Task<bool> PgBuildRepository::markFailed(std::string buildId) const {
    const auto rows = co_await database_->execSqlCoro(
        "UPDATE builds SET status = 'failed' WHERE id = $1::uuid AND status <> 'ready' "
        "RETURNING id",
        buildId);

    co_return !rows.empty();
}

drogon::Task<bool> PgBuildRepository::remove(std::string buildId,
                                             std::optional<domain::NewAuditEntry> audit) const {
    // build_files goes with it by cascade; the blobs those rows named are left alone, because
    // another build may still reference them and answering that is the collector's job.
    const auto rows = co_await database_->execSqlCoro(
        "WITH deleted AS (DELETE FROM builds WHERE id = $1::uuid RETURNING id), " +
            auditArm("deleted", 2) + "SELECT id FROM deleted",
        buildId,
        auditParameter(audit));

    co_return !rows.empty();
}

// ---------------------------------------------------------------------------
// Media
// ---------------------------------------------------------------------------

PgMediaRepository::PgMediaRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<Result<IMediaRepository::Stored>>
PgMediaRepository::create(domain::NewGameMedia media) const {
    // One statement, for the reason D15 gives about upload offsets: a publisher replacing a
    // cover must never observe a game with none, and a read-then-write leaves exactly that
    // window. `previous` reads the pre-command snapshot, so it names the file the upsert is
    // about to displace even though RETURNING can only describe the row that survives.
    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH previous AS (
                SELECT storage_key FROM game_media
                WHERE game_id = $1::uuid AND kind = $2::game_media_kind
                  AND kind IN ('cover', 'banner', 'logo')
            ),
            upserted AS (
                INSERT INTO game_media
                    (game_id, kind, storage_key, sha256, content_type, size_bytes,
                     alt_text, sort_order)
                VALUES ($1::uuid, $2::game_media_kind, $3, $4, $5, $6, $7, $8)
                ON CONFLICT (game_id, kind) WHERE kind IN ('cover', 'banner', 'logo')
                DO UPDATE SET storage_key  = excluded.storage_key,
                              sha256       = excluded.sha256,
                              content_type = excluded.content_type,
                              size_bytes   = excluded.size_bytes,
                              alt_text     = excluded.alt_text,
                              sort_order   = excluded.sort_order
                RETURNING *
            ), )") +
            auditArm("upserted", 9) + "SELECT " + MEDIA_COLUMNS +
            R"(, COALESCE((SELECT storage_key FROM previous), '') AS replaced_storage_key
               FROM upserted m)",
        media.gameId,
        std::string(domain::toString(media.kind)),
        media.storageKey,
        media.sha256,
        media.contentType,
        number(media.sizeBytes),
        media.altText,
        number(media.sortOrder),
        auditParameter(media.audit));

    if (rows.empty()) {
        co_return Result<Stored>::failure(ErrorCode::NotFound, "no such game");
    }

    Stored stored;
    stored.media = mapMedia(rows[0]);
    stored.replacedStorageKey = rows[0]["replaced_storage_key"].as<std::string>();
    // Replacing an image with itself is a no-op on disk, and reporting the key as displaced
    // would make the caller delete the file the surviving row points at.
    if (stored.replacedStorageKey == stored.media.storageKey) {
        stored.replacedStorageKey.clear();
    }
    co_return Result<Stored>::success(std::move(stored));
}

drogon::Task<std::vector<domain::GameMedia>>
PgMediaRepository::listForGame(std::string gameId) const {
    const auto rows =
        co_await database_->execSqlCoro(std::string("SELECT ") + MEDIA_COLUMNS +
                                            R"( FROM game_media m WHERE m.game_id = $1::uuid
                ORDER BY m.kind, m.sort_order, m.created_at, m.id)",
                                        gameId);

    std::vector<domain::GameMedia> media;
    media.reserve(rows.size());
    for (const auto& row : rows) {
        media.push_back(mapMedia(row));
    }
    co_return media;
}

drogon::Task<std::optional<domain::GameMedia>> PgMediaRepository::findById(std::string id) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + MEDIA_COLUMNS + " FROM game_media m WHERE m.id = $1::uuid", id);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapMedia(rows[0]);
}

drogon::Task<std::optional<domain::GameMedia>>
PgMediaRepository::update(std::string id, domain::GameMediaUpdate changes) const {
    std::optional<std::string> sortOrder;
    if (changes.sortOrder.has_value()) {
        sortOrder = number(*changes.sortOrder);
    }

    const auto rows = co_await database_->execSqlCoro(std::string(R"(
            WITH updated AS (
                UPDATE game_media SET
                    alt_text   = COALESCE($2, alt_text),
                    sort_order = COALESCE($3::integer, sort_order)
                WHERE id = $1::uuid
                RETURNING *
            ), )") + auditArm("updated", 4) + "SELECT " + MEDIA_COLUMNS +
                                                          " FROM updated m",
                                                      id,
                                                      changes.altText,
                                                      sortOrder,
                                                      auditParameter(changes.audit));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapMedia(rows[0]);
}

drogon::Task<std::optional<domain::GameMedia>>
PgMediaRepository::remove(std::string id, std::optional<domain::NewAuditEntry> audit) const {
    const auto rows = co_await database_->execSqlCoro(std::string(R"(
            WITH deleted AS (
                DELETE FROM game_media WHERE id = $1::uuid RETURNING *
            ), )") + auditArm("deleted", 2) + "SELECT " + MEDIA_COLUMNS +
                                                          " FROM deleted m",
                                                      id,
                                                      auditParameter(audit));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapMedia(rows[0]);
}

drogon::Task<int> PgMediaRepository::countForGame(std::string gameId,
                                                  domain::MediaKind kind) const {
    const auto rows =
        co_await database_->execSqlCoro("SELECT count(*) AS total FROM game_media "
                                        "WHERE game_id = $1::uuid AND kind = $2::game_media_kind",
                                        gameId,
                                        std::string(domain::toString(kind)));

    co_return static_cast<int>(rows[0]["total"].as<int64_t>());
}

drogon::Task<bool> PgMediaRepository::isStorageKeyReferenced(std::string storageKey) const {
    const auto rows = co_await database_->execSqlCoro(
        "SELECT 1 FROM game_media WHERE storage_key = $1 "
        "UNION ALL SELECT 1 FROM publisher_profiles WHERE avatar_storage_key = $1 LIMIT 1",
        storageKey);

    co_return !rows.empty();
}

// ---------------------------------------------------------------------------
// Patch notes
// ---------------------------------------------------------------------------

PgPatchNoteRepository::PgPatchNoteRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<Result<domain::PatchNote>>
PgPatchNoteRepository::create(domain::NewPatchNote note) const {
    // The author's display name comes from a join, which INSERT ... RETURNING cannot do, so
    // the insert feeds a CTE the outer query joins as usual - the same shape games use.
    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH inserted AS (
                INSERT INTO patch_notes
                    (game_id, game_version_id, title, body_markdown, author_user_id, published_at)
                VALUES ($1::uuid, NULLIF($2, '')::uuid, $3, $4, $5::uuid,
                        CASE WHEN $6::boolean THEN now() ELSE NULL END)
                RETURNING *
            ), )") +
            auditArm("inserted", 7) + "SELECT " + PATCH_NOTE_COLUMNS +
            " FROM inserted n LEFT JOIN users a ON a.id = n.author_user_id",
        note.gameId,
        note.gameVersionId,
        note.title,
        note.bodyMarkdown,
        note.authorUserId,
        note.publish ? "true" : "false",
        auditParameter(note.audit));

    if (rows.empty()) {
        co_return Result<domain::PatchNote>::failure(ErrorCode::NotFound, "no such game");
    }
    co_return Result<domain::PatchNote>::success(mapPatchNote(rows[0]));
}

drogon::Task<std::optional<domain::PatchNote>>
PgPatchNoteRepository::findById(std::string id) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + PATCH_NOTE_COLUMNS + PATCH_NOTE_SOURCE + " WHERE n.id = $1::uuid",
        id);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapPatchNote(rows[0]);
}

drogon::Task<PatchNotePage> PgPatchNoteRepository::search(PatchNoteQuery query) const {
    const std::string filter =
        " WHERE n.game_id = $1::uuid AND ($2::boolean OR n.published_at IS NOT NULL) ";

    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + PATCH_NOTE_COLUMNS + PATCH_NOTE_SOURCE + filter +
            // Newest first, and a draft has no publication date, so it is ordered by when it
            // was written instead of sinking to the end of the publisher's own list.
            " ORDER BY COALESCE(n.published_at, n.created_at) DESC, n.id LIMIT $3 OFFSET $4",
        query.gameId,
        query.includeUnpublished ? "true" : "false",
        number(query.limit),
        number(query.offset));

    PatchNotePage page;
    page.items.reserve(rows.size());
    for (const auto& row : rows) {
        page.items.push_back(mapPatchNote(row));
    }

    const auto totals = co_await database_->execSqlCoro(
        std::string("SELECT count(*) AS total FROM patch_notes n ") + filter,
        query.gameId,
        query.includeUnpublished ? "true" : "false");
    page.total = totals[0]["total"].as<int64_t>();
    co_return page;
}

drogon::Task<std::optional<domain::PatchNote>>
PgPatchNoteRepository::update(std::string id, domain::PatchNoteUpdate changes) const {
    std::optional<std::string> published;
    if (changes.published.has_value()) {
        published = *changes.published ? "true" : "false";
    }

    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH updated AS (
                UPDATE patch_notes SET
                    title           = COALESCE($2, title),
                    body_markdown   = COALESCE($3, body_markdown),
                    game_version_id = CASE WHEN $4::text IS NULL THEN game_version_id
                                           WHEN $4 = '' THEN NULL
                                           ELSE $4::uuid END,
                    published_at    = CASE WHEN $5::boolean IS NULL THEN published_at
                                           WHEN $5::boolean THEN COALESCE(published_at, now())
                                           ELSE NULL END
                WHERE id = $1::uuid
                RETURNING *
            ), )") +
            auditArm("updated", 6) + "SELECT " + PATCH_NOTE_COLUMNS +
            " FROM updated n LEFT JOIN users a ON a.id = n.author_user_id",
        id,
        changes.title,
        changes.bodyMarkdown,
        changes.gameVersionId,
        published,
        auditParameter(changes.audit));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapPatchNote(rows[0]);
}

drogon::Task<bool> PgPatchNoteRepository::remove(std::string id,
                                                 std::optional<domain::NewAuditEntry> audit) const {
    const auto rows = co_await database_->execSqlCoro(
        "WITH deleted AS (DELETE FROM patch_notes WHERE id = $1::uuid RETURNING id), " +
            auditArm("deleted", 2) + "SELECT id FROM deleted",
        id,
        auditParameter(audit));

    co_return !rows.empty();
}

// ---------------------------------------------------------------------------
// Library
// ---------------------------------------------------------------------------

PgLibraryRepository::PgLibraryRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<bool> PgLibraryRepository::add(std::string userId, std::string gameId) const {
    // Selecting the game id rather than passing it straight through makes the insert a no-op
    // for a game that does not exist, which the EXISTS below then reports as false.
    const auto rows = co_await database_->execSqlCoro(
        R"(WITH inserted AS (
               INSERT INTO user_games (user_id, game_id)
               SELECT $1::uuid, g.id FROM games g WHERE g.id = $2::uuid
               ON CONFLICT (user_id, game_id) DO NOTHING
               RETURNING game_id
           )
           SELECT EXISTS (SELECT 1 FROM inserted)
               OR EXISTS (SELECT 1 FROM user_games
                          WHERE user_id = $1::uuid AND game_id = $2::uuid) AS present)",
        userId,
        gameId);

    co_return !rows.empty() && rows[0]["present"].as<bool>();
}

drogon::Task<bool> PgLibraryRepository::remove(std::string userId, std::string gameId) const {
    const auto rows = co_await database_->execSqlCoro(
        "DELETE FROM user_games WHERE user_id = $1::uuid AND game_id = $2::uuid RETURNING game_id",
        userId,
        gameId);

    co_return !rows.empty();
}

drogon::Task<bool> PgLibraryRepository::contains(std::string userId, std::string gameId) const {
    const auto rows = co_await database_->execSqlCoro(
        "SELECT 1 FROM user_games WHERE user_id = $1::uuid AND game_id = $2::uuid", userId, gameId);

    co_return !rows.empty();
}

drogon::Task<std::vector<domain::Game>> PgLibraryRepository::list(std::string userId) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + GAME_COLUMNS +
            " FROM user_games ug"
            " JOIN games g ON g.id = ug.game_id"
            " JOIN users u ON u.id = g.publisher_user_id"
            " WHERE ug.user_id = $1::uuid"
            " ORDER BY g.release_date DESC NULLS LAST, g.created_at DESC, g.id",
        userId);

    std::vector<domain::Game> games;
    games.reserve(rows.size());
    for (const auto& row : rows) {
        games.push_back(mapGame(row));
    }
    co_return games;
}

} // namespace launcher::repositories::postgres
