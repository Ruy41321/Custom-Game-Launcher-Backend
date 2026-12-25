#include "repositories/postgres/PgPublisherRepository.h"

#include <utility>

#include "repositories/postgres/PgSupport.h"

namespace launcher::repositories::postgres {
namespace {

constexpr const char* PROFILE_COLUMNS = R"(
    u.id, u.display_name, COALESCE(p.bio, '') AS bio,
    COALESCE(p.avatar_storage_key, '') AS avatar_storage_key,
    count(g.id) FILTER (WHERE g.category = 'game')  AS game_count,
    count(g.id) FILTER (WHERE g.category = 'other') AS other_count
)";

domain::PublisherProfile mapProfile(const drogon::orm::Row& row) {
    domain::PublisherProfile profile;
    profile.id = row["id"].as<std::string>();
    profile.displayName = row["display_name"].as<std::string>();
    profile.bio = row["bio"].as<std::string>();
    profile.avatarStorageKey = row["avatar_storage_key"].as<std::string>();
    profile.gameCount = row["game_count"].as<int64_t>();
    profile.otherCount = row["other_count"].as<int64_t>();
    return profile;
}

} // namespace

PgPublisherRepository::PgPublisherRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<PublisherPage> PgPublisherRepository::search(PublisherQuery query) const {
    constexpr const char* FILTER =
        " WHERE u.is_active AND ($1 = '' OR u.display_name ILIKE '%' || $1 || '%') ";

    // The join, not the outer one `findById` uses, is what leaves out whoever has published
    // nothing public.
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + PROFILE_COLUMNS +
            " FROM users u"
            " JOIN games g ON g.publisher_user_id = u.id AND g.visibility = 'public'"
            " LEFT JOIN publisher_profiles p ON p.user_id = u.id" +
            FILTER +
            " GROUP BY u.id, p.user_id"
            " ORDER BY lower(u.display_name), u.id LIMIT $2 OFFSET $3",
        query.search,
        number(query.limit),
        number(query.offset));

    const auto totals = co_await database_->execSqlCoro(
        std::string("SELECT count(*) AS total FROM users u") + FILTER +
            " AND EXISTS (SELECT 1 FROM games g WHERE g.publisher_user_id = u.id"
            "             AND g.visibility = 'public')",
        query.search);

    PublisherPage page;
    page.total = totals[0]["total"].as<int64_t>();
    page.items.reserve(rows.size());
    for (const auto& row : rows) {
        page.items.push_back(mapProfile(row));
    }
    co_return page;
}

drogon::Task<std::optional<domain::PublisherProfile>>
PgPublisherRepository::findById(std::string userId) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + PROFILE_COLUMNS +
            " FROM users u"
            " LEFT JOIN games g ON g.publisher_user_id = u.id AND g.visibility = 'public'"
            " LEFT JOIN publisher_profiles p ON p.user_id = u.id"
            " WHERE u.id = $1::uuid GROUP BY u.id, p.user_id",
        userId);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapProfile(rows[0]);
}

drogon::Task<bool> PgPublisherRepository::setBio(std::string userId,
                                                 std::string bio,
                                                 std::optional<domain::NewAuditEntry> audit) const {
    const auto rows = co_await database_->execSqlCoro(std::string(R"(
            WITH written AS (
                INSERT INTO publisher_profiles (user_id, bio)
                SELECT id, $2 FROM users WHERE id = $1::uuid AND is_active
                ON CONFLICT (user_id) DO UPDATE SET bio = excluded.bio, updated_at = now()
                RETURNING user_id
            ), )") + auditArm("written", 3, "user_id") + "SELECT user_id FROM written",
                                                      userId,
                                                      bio,
                                                      auditParameter(audit));
    co_return !rows.empty();
}

drogon::Task<std::optional<std::string>> PgPublisherRepository::setAvatar(
    std::string userId, std::string storageKey, std::optional<domain::NewAuditEntry> audit) const {
    // `previous` reads the snapshot from before the write, which is how one statement can both
    // replace the key and say what it replaced.
    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH previous AS (
                SELECT avatar_storage_key FROM publisher_profiles WHERE user_id = $1::uuid
            ), written AS (
                INSERT INTO publisher_profiles (user_id, avatar_storage_key)
                SELECT id, NULLIF($2, '') FROM users WHERE id = $1::uuid AND is_active
                ON CONFLICT (user_id)
                    DO UPDATE SET avatar_storage_key = excluded.avatar_storage_key,
                                  updated_at = now()
                RETURNING user_id
            ), )") +
            auditArm("written", 3, "user_id") +
            R"(SELECT COALESCE((SELECT avatar_storage_key FROM previous), '') AS replaced
               FROM written)",
        userId,
        storageKey,
        auditParameter(audit));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    auto replaced = rows[0]["replaced"].as<std::string>();
    co_return replaced == storageKey ? std::string{} : replaced;
}

drogon::Task<std::optional<std::string>>
PgPublisherRepository::clear(std::string userId, domain::NewAuditEntry audit) const {
    const auto rows = co_await database_->execSqlCoro(
        R"(
            WITH cleared AS (
                DELETE FROM publisher_profiles WHERE user_id = $1::uuid
                RETURNING COALESCE(avatar_storage_key, '') AS avatar
            ),
            logged AS (
                INSERT INTO audit_log (actor_user_id, action, entity_type, entity_id, metadata)
                SELECT NULLIF($2, '')::uuid, $3, $4, $5, $6::jsonb FROM cleared
            )
            SELECT avatar FROM cleared
        )",
        userId,
        audit.actorUserId,
        audit.action,
        audit.entityType,
        audit.entityId,
        auditMetadataJson(audit.metadata));

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return rows[0]["avatar"].as<std::string>();
}

} // namespace launcher::repositories::postgres
