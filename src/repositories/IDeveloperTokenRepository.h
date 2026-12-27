#pragma once

#include <drogon/utils/coroutine.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "common/Result.h"
#include "domain/AuditEntry.h"
#include "domain/DeveloperToken.h"

namespace launcher::repositories {

/// A presented token together with the account behind it, both as they are now. Permissions come
/// with it because a token outlives any decision taken when it was made: a role removed this
/// morning has to stop it this morning.
struct TokenHolder {
    domain::TokenGrant grant;
    std::string userId;
    std::string email;
    std::vector<std::string> permissions;
    bool isActive{false};
    bool passwordChangeRequired{false};
    bool isRevoked{false};
    bool isExpired{false};
};

/// Every method takes its arguments by value: see IUserRepository.
class IDeveloperTokenRepository {
  public:
    virtual ~IDeveloperTokenRepository() = default;

    /// Conflict when the account already has as many working tokens as it may, NotFound when one
    /// of the games is not its own.
    virtual drogon::Task<common::Result<domain::DeveloperToken>>
    create(domain::NewDeveloperToken token, domain::NewAuditEntry audit) const = 0;

    /// Newest first, revoked and expired ones included until they are swept.
    virtual drogon::Task<std::vector<domain::DeveloperToken>>
    listForUser(std::string userId) const = 0;

    virtual drogon::Task<std::optional<domain::DeveloperToken>> find(std::string userId,
                                                                     std::string tokenId) const = 0;

    /// False when the account has no such token. Revoking one twice is not an error and is
    /// recorded once.
    virtual drogon::Task<bool>
    revoke(std::string userId, std::string tokenId, domain::NewAuditEntry audit) const = 0;

    /// Nullopt when no token has this hash. Notes the use, at most once a minute: an upload is
    /// thousands of requests and the answer people want is "today" or "in March".
    virtual drogon::Task<std::optional<TokenHolder>> authenticate(std::string tokenHash) const = 0;

    /// Forgets tokens that stopped working more than `days` ago. The audit log keeps their names.
    virtual drogon::Task<std::size_t> deleteFinished(int days) const = 0;
};

} // namespace launcher::repositories
