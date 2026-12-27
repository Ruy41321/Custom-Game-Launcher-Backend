#include "repositories/postgres/PgDeveloperTokenRepository.h"

#include <json/json.h>

#include <sstream>
#include <utility>

#include "repositories/postgres/PgSupport.h"

namespace launcher::repositories::postgres {
namespace {

using common::ErrorCode;
using common::Result;

constexpr const char* TOKEN_COLUMNS = R"(
    t.id, t.name, t.hint, array_to_string(t.scopes, ',') AS scopes, t.all_games,
    to_char(t.created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS created_at,
    to_char(t.expires_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS expires_at,
    COALESCE(to_char(t.last_used_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"'), '')
        AS last_used_at,
    COALESCE(to_char(t.revoked_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"'), '')
        AS revoked_at,
    (t.expires_at <= now()) AS expired,
    COALESCE((SELECT json_agg(json_build_object('id', g.id, 'title', g.title)
                              ORDER BY lower(g.title), g.id)::text
              FROM developer_token_games tg JOIN games g ON g.id = tg.game_id
              WHERE tg.token_id = t.id), '[]') AS games
)";

/// Scopes, permission keys and uuids: none can hold a comma.
std::vector<std::string> splitList(const std::string& packed) {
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

std::string joinScopes(const std::vector<domain::TokenScope>& scopes) {
    std::string packed;
    for (const auto scope : scopes) {
        packed += packed.empty() ? "" : ",";
        packed += domain::toString(scope);
    }
    return packed;
}

/// A name this server does not know is dropped: the token was made by a newer one, and what it
/// allowed there means nothing here.
std::vector<domain::TokenScope> parseScopes(const std::string& packed) {
    std::vector<domain::TokenScope> scopes;
    for (const auto& name : splitList(packed)) {
        if (const auto scope = domain::parseTokenScope(name); scope.has_value()) {
            scopes.push_back(*scope);
        }
    }
    return scopes;
}

domain::DeveloperToken mapToken(const drogon::orm::Row& row) {
    domain::DeveloperToken token;
    token.id = row["id"].as<std::string>();
    token.name = row["name"].as<std::string>();
    token.hint = row["hint"].as<std::string>();
    token.scopes = parseScopes(row["scopes"].as<std::string>());
    token.allGames = row["all_games"].as<bool>();
    token.createdAt = row["created_at"].as<std::string>();
    token.expiresAt = row["expires_at"].as<std::string>();
    token.lastUsedAt = row["last_used_at"].as<std::string>();
    token.revokedAt = row["revoked_at"].as<std::string>();
    token.expired = row["expired"].as<bool>();

    Json::Value games;
    std::istringstream stream(row["games"].as<std::string>());
    if (Json::parseFromStream(Json::CharReaderBuilder{}, stream, &games, nullptr)) {
        for (const auto& game : games) {
            token.games.push_back({game["id"].asString(), game["title"].asString()});
        }
    }
    return token;
}

} // namespace

PgDeveloperTokenRepository::PgDeveloperTokenRepository(drogon::orm::DbClientPtr database)
    : database_(std::move(database)) {}

drogon::Task<Result<domain::DeveloperToken>>
PgDeveloperTokenRepository::create(domain::NewDeveloperToken token,
                                   domain::NewAuditEntry audit) const {
    // The two conditions are part of the insert, and reported beside it, so that a refusal says
    // which one it was without asking again.
    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH wanted AS (
                SELECT DISTINCT t.value::uuid AS id
                FROM jsonb_array_elements_text($7::jsonb) AS t(value)
            ), allowed AS (
                SELECT (SELECT count(*) FROM developer_tokens
                        WHERE user_id = $1::uuid AND revoked_at IS NULL AND expires_at > now())
                           < $9::integer AS has_room,
                       NOT EXISTS (SELECT 1 FROM wanted w WHERE NOT EXISTS (
                           SELECT 1 FROM games g
                           WHERE g.id = w.id AND g.publisher_user_id = $1::uuid)) AS owns_games
            ), inserted AS (
                INSERT INTO developer_tokens
                    (user_id, name, token_hash, hint, scopes, all_games, expires_at)
                SELECT $1::uuid, $2, $3, $4, string_to_array($5, ','), $6::boolean,
                       now() + make_interval(days => $8::integer)
                FROM allowed WHERE has_room AND owns_games
                RETURNING id
            ), linked AS (
                INSERT INTO developer_token_games (token_id, game_id)
                SELECT i.id, w.id FROM inserted i CROSS JOIN wanted w
            ), )") +
            auditArm("inserted", 10) +
            R"(SELECT has_room, owns_games, COALESCE((SELECT id::text FROM inserted), '') AS id
               FROM allowed)",
        token.userId,
        token.name,
        token.tokenHash,
        token.hint,
        joinScopes(token.scopes),
        token.allGames ? "true" : "false",
        jsonArrayParameter(token.gameIds),
        number(token.lifetimeDays),
        number(domain::MAX_ACTIVE_TOKENS_PER_USER),
        auditParameter(audit));

    if (!rows[0]["owns_games"].as<bool>()) {
        co_return Result<domain::DeveloperToken>::failure(ErrorCode::NotFound, "no such game");
    }
    if (!rows[0]["has_room"].as<bool>()) {
        co_return Result<domain::DeveloperToken>::failure(
            ErrorCode::Conflict,
            "this account already has " + std::to_string(domain::MAX_ACTIVE_TOKENS_PER_USER) +
                " working developer tokens; revoke one first");
    }

    // Read back rather than returned: a statement does not see the games its own CTE linked.
    auto created = co_await find(token.userId, rows[0]["id"].as<std::string>());
    if (!created.has_value()) {
        co_return Result<domain::DeveloperToken>::failure(ErrorCode::NotFound, "no such token");
    }
    co_return Result<domain::DeveloperToken>::success(std::move(*created));
}

drogon::Task<std::vector<domain::DeveloperToken>>
PgDeveloperTokenRepository::listForUser(std::string userId) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + TOKEN_COLUMNS +
            " FROM developer_tokens t WHERE t.user_id = $1::uuid ORDER BY t.created_at DESC, t.id",
        userId);

    std::vector<domain::DeveloperToken> tokens;
    tokens.reserve(rows.size());
    for (const auto& row : rows) {
        tokens.push_back(mapToken(row));
    }
    co_return tokens;
}

drogon::Task<std::optional<domain::DeveloperToken>>
PgDeveloperTokenRepository::find(std::string userId, std::string tokenId) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string("SELECT ") + TOKEN_COLUMNS +
            " FROM developer_tokens t WHERE t.user_id = $1::uuid AND t.id = $2::uuid",
        userId,
        tokenId);

    if (rows.empty()) {
        co_return std::nullopt;
    }
    co_return mapToken(rows[0]);
}

drogon::Task<bool> PgDeveloperTokenRepository::revoke(std::string userId,
                                                      std::string tokenId,
                                                      domain::NewAuditEntry audit) const {
    const auto rows = co_await database_->execSqlCoro(
        std::string(R"(
            WITH revoked AS (
                UPDATE developer_tokens SET revoked_at = now()
                WHERE id = $2::uuid AND user_id = $1::uuid AND revoked_at IS NULL
                RETURNING id
            ), )") +
            auditArm("revoked", 3) +
            "SELECT id FROM developer_tokens WHERE id = $2::uuid AND user_id = $1::uuid",
        userId,
        tokenId,
        auditParameter(audit));

    co_return !rows.empty();
}

drogon::Task<std::optional<TokenHolder>>
PgDeveloperTokenRepository::authenticate(std::string tokenHash) const {
    const auto rows = co_await database_->execSqlCoro(
        R"(
            WITH used AS (
                UPDATE developer_tokens SET last_used_at = now()
                WHERE token_hash = $1 AND revoked_at IS NULL AND expires_at > now()
                  AND (last_used_at IS NULL OR last_used_at < now() - interval '1 minute')
            )
            SELECT t.id, t.name, array_to_string(t.scopes, ',') AS scopes, t.all_games,
                   (t.revoked_at IS NOT NULL) AS revoked, (t.expires_at <= now()) AS expired,
                   u.id AS user_id, u.email, u.is_active, u.password_change_required,
                   COALESCE((SELECT string_agg(tg.game_id::text, ',')
                             FROM developer_token_games tg WHERE tg.token_id = t.id), '')
                       AS game_ids,
                   COALESCE((SELECT string_agg(DISTINCT p.key, ',')
                             FROM user_roles ur
                             JOIN role_permissions rp ON rp.role_id = ur.role_id
                             JOIN permissions p ON p.id = rp.permission_id
                             WHERE ur.user_id = u.id), '') AS permissions
            FROM developer_tokens t JOIN users u ON u.id = t.user_id
            WHERE t.token_hash = $1
        )",
        tokenHash);

    if (rows.empty()) {
        co_return std::nullopt;
    }

    TokenHolder holder;
    holder.grant.id = rows[0]["id"].as<std::string>();
    holder.grant.name = rows[0]["name"].as<std::string>();
    holder.grant.scopes = parseScopes(rows[0]["scopes"].as<std::string>());
    holder.grant.allGames = rows[0]["all_games"].as<bool>();
    holder.grant.gameIds = splitList(rows[0]["game_ids"].as<std::string>());
    holder.userId = rows[0]["user_id"].as<std::string>();
    holder.email = rows[0]["email"].as<std::string>();
    holder.permissions = splitList(rows[0]["permissions"].as<std::string>());
    holder.isActive = rows[0]["is_active"].as<bool>();
    holder.passwordChangeRequired = rows[0]["password_change_required"].as<bool>();
    holder.isRevoked = rows[0]["revoked"].as<bool>();
    holder.isExpired = rows[0]["expired"].as<bool>();
    co_return holder;
}

drogon::Task<std::size_t> PgDeveloperTokenRepository::deleteFinished(int days) const {
    const auto rows =
        co_await database_->execSqlCoro("DELETE FROM developer_tokens "
                                        "WHERE LEAST(expires_at, COALESCE(revoked_at, expires_at)) "
                                        "      < now() - make_interval(days => $1::integer)",
                                        number(days));

    co_return rows.affectedRows();
}

} // namespace launcher::repositories::postgres
