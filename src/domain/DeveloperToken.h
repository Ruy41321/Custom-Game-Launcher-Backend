#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/Result.h"

namespace launcher::domain {

/// What a developer token may do. The names on the wire are a contract: a stored token names
/// them, so they are added to and never renamed.
enum class TokenScope {
    Read,            ///< own games, drafts, versions, builds and quota
    Profile,         ///< the public description and picture
    CreateGames,     ///< new games, as drafts
    EditGames,       ///< title, texts, tags, category, date
    Visibility,      ///< draft, unlisted, public
    Media,           ///< pictures and videos, deleting them included
    Devlog,          ///< devlog notes, publishing and deleting them included
    UploadBuilds,    ///< draft versions and the builds under them
    PublishVersions, ///< publishing, withdrawing, and changing what is already published
    Delete,          ///< builds, versions and games
};

inline constexpr TokenScope ALL_TOKEN_SCOPES[] = {
    TokenScope::Read,
    TokenScope::Profile,
    TokenScope::CreateGames,
    TokenScope::EditGames,
    TokenScope::Visibility,
    TokenScope::Media,
    TokenScope::Devlog,
    TokenScope::UploadBuilds,
    TokenScope::PublishVersions,
    TokenScope::Delete,
};

const char* toString(TokenScope scope);

std::optional<TokenScope> parseTokenScope(std::string_view name);

/// Starts every secret, so that a leaked one can be recognised in a log or a repository, and so
/// that the filter knows it is not looking at a JWT.
inline constexpr std::string_view DEVELOPER_TOKEN_PREFIX = "gldev_";

/// The prefix and four more characters: what a list shows to tell two tokens apart.
inline constexpr std::size_t DEVELOPER_TOKEN_HINT_LENGTH = DEVELOPER_TOKEN_PREFIX.size() + 4;

inline constexpr std::size_t MAX_TOKEN_NAME_LENGTH = 100;
inline constexpr std::size_t MAX_TOKEN_GAMES = 100;
inline constexpr int MAX_ACTIVE_TOKENS_PER_USER = 20;
inline constexpr int DEFAULT_TOKEN_LIFETIME_DAYS = 90;
inline constexpr int MAX_TOKEN_LIFETIME_DAYS = 366;

inline bool looksLikeDeveloperToken(std::string_view credential) {
    return credential.substr(0, DEVELOPER_TOKEN_PREFIX.size()) == DEVELOPER_TOKEN_PREFIX;
}

/// The refusal every service gives when the account may and the token may not. It names the
/// scope, because creating a token that has it is the only thing to do about it.
common::Error tokenScopeMissing(TokenScope scope);

common::VoidResult validateTokenName(std::string_view name);

/// The limits a request made with a developer token runs under. They only ever narrow what the
/// account may do: every rule is written as "the account may, and the token allows it".
struct TokenGrant {
    std::string id;
    std::string name;
    std::vector<TokenScope> scopes;
    bool allGames{false};
    std::vector<std::string> gameIds;

    bool has(TokenScope scope) const {
        return std::find(scopes.begin(), scopes.end(), scope) != scopes.end();
    }

    bool reaches(std::string_view gameId) const {
        return allGames || std::find(gameIds.begin(), gameIds.end(), gameId) != gameIds.end();
    }
};

struct TokenGame {
    std::string id;
    std::string title;
};

/// A token as its owner sees it. There is no field for the secret, because nothing has it.
struct DeveloperToken {
    std::string id;
    std::string name;
    std::string hint;
    std::vector<TokenScope> scopes;
    bool allGames{false};
    std::vector<TokenGame> games;
    std::string createdAt;
    std::string expiresAt;
    std::string lastUsedAt; ///< empty when it was never used
    std::string revokedAt;  ///< empty while it works
    bool expired{false};
};

struct NewDeveloperToken {
    std::string userId;
    std::string name;
    std::string tokenHash;
    std::string hint;
    std::vector<TokenScope> scopes;
    bool allGames{false};
    std::vector<std::string> gameIds;
    int lifetimeDays{DEFAULT_TOKEN_LIFETIME_DAYS};
};

} // namespace launcher::domain
