#include "services/DeveloperTokenService.h"

#include <algorithm>
#include <utility>

#include "common/Hash.h"
#include "common/Random.h"
#include "domain/Role.h"
#include "domain/Validation.h"
#include "domain/ValidationRules.h"

namespace launcher::services {
namespace {

using common::Error;
using common::ErrorCode;
using common::Result;
using common::VoidResult;
using domain::Actor;
using domain::DeveloperToken;
using domain::TokenScope;

constexpr const char* NO_SUCH_TOKEN = "no such developer token";

/// How long a finished token stays in its owner's list, so that "why did the script stop
/// working" has an answer there.
constexpr int FINISHED_TOKEN_DAYS = 30;

constexpr std::string_view OPERATOR_PERMISSION_PREFIX = "admin.";

Error sessionRequired() {
    return {ErrorCode::Forbidden,
            "developer tokens are managed from a signed-in session",
            domain::rules::TOKEN_NOT_ACCEPTED};
}

std::string joined(const std::vector<std::string>& items) {
    std::string text;
    for (const auto& item : items) {
        text += text.empty() ? item : "," + item;
    }
    return text;
}

} // namespace

DeveloperTokenService::DeveloperTokenService(const repositories::IDeveloperTokenRepository& tokens,
                                             const repositories::IUserRepository& users)
    : tokens_(tokens),
      users_(users) {}

drogon::Task<Result<DeveloperTokenService::Created>>
DeveloperTokenService::create(Actor actor, CreateDeveloperTokenCommand command) const {
    if (actor.token.has_value()) {
        co_return Result<Created>::failure(sessionRequired());
    }
    if (!actor.can(domain::permissions::GAME_PUBLISH)) {
        co_return Result<Created>::failure(ErrorCode::Forbidden,
                                           "you do not have permission to publish games");
    }

    domain::NewDeveloperToken token;
    token.userId = actor.userId;
    token.name = domain::trim(command.name);
    if (auto valid = domain::validateTokenName(token.name); !valid.ok()) {
        co_return Result<Created>::failure(valid.error());
    }

    for (const auto& name : command.scopes) {
        const auto scope = domain::parseTokenScope(name);
        if (!scope.has_value()) {
            co_return Result<Created>::failure(ErrorCode::InvalidInput,
                                               "scopes holds a name this server does not know");
        }
        if (std::find(token.scopes.begin(), token.scopes.end(), *scope) == token.scopes.end()) {
            token.scopes.push_back(*scope);
        }
    }
    if (token.scopes.empty()) {
        co_return Result<Created>::failure(ErrorCode::InvalidInput,
                                           "scopes must name at least one scope");
    }

    if (command.lifetimeDays < 1 || command.lifetimeDays > domain::MAX_TOKEN_LIFETIME_DAYS) {
        co_return Result<Created>::failure(ErrorCode::InvalidInput,
                                           "expiresInDays must be between 1 and " +
                                               std::to_string(domain::MAX_TOKEN_LIFETIME_DAYS));
    }
    token.lifetimeDays = static_cast<int>(command.lifetimeDays);

    token.allGames = command.allGames;
    if (command.allGames && !command.gameIds.empty()) {
        co_return Result<Created>::failure(ErrorCode::InvalidInput,
                                           "gameIds and allGames cannot be used together");
    }
    // With no game at all a token is only any use for making its own, which is a good way to let
    // a tool start a new game without showing it the others.
    const bool startsItsOwn =
        std::find(token.scopes.begin(), token.scopes.end(), TokenScope::CreateGames) !=
        token.scopes.end();
    if (!command.allGames && command.gameIds.empty() && !startsItsOwn) {
        co_return Result<Created>::failure(ErrorCode::InvalidInput,
                                           "gameIds must name at least one game");
    }
    if (command.gameIds.size() > domain::MAX_TOKEN_GAMES) {
        co_return Result<Created>::failure(ErrorCode::InvalidInput,
                                           "gameIds must not name more than " +
                                               std::to_string(domain::MAX_TOKEN_GAMES) + " games");
    }
    for (const auto& gameId : command.gameIds) {
        if (!domain::isUuid(gameId)) {
            co_return Result<Created>::failure(ErrorCode::InvalidInput, "gameIds must hold ids");
        }
    }
    token.gameIds = std::move(command.gameIds);

    Created created;
    created.secret = std::string(domain::DEVELOPER_TOKEN_PREFIX) + common::randomUrlSafeToken();
    token.tokenHash = common::sha256Hex(created.secret);
    token.hint = created.secret.substr(0, domain::DEVELOPER_TOKEN_HINT_LENGTH);

    std::vector<std::string> scopeNames;
    for (const auto scope : token.scopes) {
        scopeNames.emplace_back(domain::toString(scope));
    }
    domain::NewAuditEntry audit;
    audit.actorUserId = actor.userId;
    audit.action = domain::auditActions::DEVELOPER_TOKEN_CREATED;
    audit.entityType = domain::auditEntities::DEVELOPER_TOKEN;
    audit.metadata = {{"tokenName", token.name},
                      {"scopes", joined(scopeNames)},
                      {"games", token.allGames ? "all" : joined(token.gameIds)},
                      {"expiresInDays", std::to_string(token.lifetimeDays)}};

    auto stored = co_await tokens_.create(std::move(token), std::move(audit));
    if (!stored.ok()) {
        co_return Result<Created>::failure(stored.error());
    }
    created.token = std::move(stored).value();
    co_return Result<Created>::success(std::move(created));
}

drogon::Task<Result<std::vector<DeveloperToken>>> DeveloperTokenService::list(Actor actor) const {
    if (actor.token.has_value()) {
        co_return Result<std::vector<DeveloperToken>>::failure(sessionRequired());
    }
    co_return Result<std::vector<DeveloperToken>>::success(
        co_await tokens_.listForUser(actor.userId));
}

drogon::Task<VoidResult> DeveloperTokenService::revoke(Actor actor, std::string tokenId) const {
    if (actor.token.has_value()) {
        co_return VoidResult::failure(sessionRequired());
    }
    if (!domain::isUuid(tokenId)) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_TOKEN);
    }

    // Not gated on `game.publish`: somebody who lost the role must still be able to take back
    // what they gave out.
    const auto existing = co_await tokens_.find(actor.userId, tokenId);
    if (!existing.has_value()) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_TOKEN);
    }

    domain::NewAuditEntry audit;
    audit.actorUserId = actor.userId;
    audit.action = domain::auditActions::DEVELOPER_TOKEN_REVOKED;
    audit.entityType = domain::auditEntities::DEVELOPER_TOKEN;
    audit.metadata = {{"tokenName", existing->name}};
    if (!co_await tokens_.revoke(actor.userId, tokenId, std::move(audit))) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_TOKEN);
    }
    co_return VoidResult::success();
}

drogon::Task<Result<DeveloperTokenService::Description>>
DeveloperTokenService::describe(Actor actor) const {
    if (!actor.token.has_value()) {
        co_return Result<Description>::failure(ErrorCode::NotFound,
                                               "this request was not made with a developer token");
    }

    auto token = co_await tokens_.find(actor.userId, actor.token->id);
    const auto user = co_await users_.findById(actor.userId);
    if (!token.has_value() || !user.has_value()) {
        co_return Result<Description>::failure(ErrorCode::NotFound, NO_SUCH_TOKEN);
    }

    Description description;
    description.token = std::move(*token);
    description.displayName = user->displayName;
    description.uploadQuotaBytes = user->uploadQuotaBytes;
    description.uploadUsedBytes = user->uploadUsedBytes;
    co_return Result<Description>::success(std::move(description));
}

drogon::Task<Result<AccessTokenClaims>>
DeveloperTokenService::authenticate(std::string secret) const {
    auto holder = co_await tokens_.authenticate(common::sha256Hex(secret));
    if (!holder.has_value()) {
        co_return Result<AccessTokenClaims>::failure(ErrorCode::Unauthenticated,
                                                     "the developer token is not valid");
    }
    // Said apart from "not valid" because whoever reads this holds the secret already, and the
    // two have different remedies.
    if (holder->isRevoked) {
        co_return Result<AccessTokenClaims>::failure(ErrorCode::Unauthenticated,
                                                     "the developer token has been revoked");
    }
    if (holder->isExpired) {
        co_return Result<AccessTokenClaims>::failure(ErrorCode::Unauthenticated,
                                                     "the developer token has expired");
    }

    std::erase_if(holder->permissions, [](const std::string& permission) {
        return permission.starts_with(OPERATOR_PERMISSION_PREFIX);
    });
    const bool mayPublish =
        std::find(holder->permissions.begin(),
                  holder->permissions.end(),
                  domain::permissions::GAME_PUBLISH) != holder->permissions.end();
    if (!holder->isActive || holder->passwordChangeRequired || !mayPublish) {
        co_return Result<AccessTokenClaims>::failure(
            ErrorCode::Unauthenticated, "the account behind this developer token cannot publish");
    }

    AccessTokenClaims claims;
    claims.userId = std::move(holder->userId);
    claims.email = std::move(holder->email);
    claims.permissions = std::move(holder->permissions);
    claims.developerToken = std::move(holder->grant);
    co_return Result<AccessTokenClaims>::success(std::move(claims));
}

drogon::Task<> DeveloperTokenService::sweepFinished() const {
    co_await tokens_.deleteFinished(FINISHED_TOKEN_DAYS);
    co_return;
}

} // namespace launcher::services
