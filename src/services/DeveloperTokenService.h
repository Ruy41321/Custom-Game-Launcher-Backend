#pragma once

#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common/Result.h"
#include "domain/Actor.h"
#include "domain/DeveloperToken.h"
#include "repositories/IDeveloperTokenRepository.h"
#include "repositories/IUserRepository.h"
#include "services/TokenService.h"

namespace launcher::services {

struct CreateDeveloperTokenCommand {
    std::string name;
    std::vector<std::string> scopes;
    bool allGames{false};
    std::vector<std::string> gameIds;
    int64_t lifetimeDays{domain::DEFAULT_TOKEN_LIFETIME_DAYS};
};

/// The credentials a publisher gives to a program.
///
/// Managing them takes a session. A token that could make tokens would make its own scopes and
/// expiry meaningless.
class DeveloperTokenService {
  public:
    DeveloperTokenService(const repositories::IDeveloperTokenRepository& tokens,
                          const repositories::IUserRepository& users);

    /// The secret is here and nowhere else: only its hash is stored.
    struct Created {
        domain::DeveloperToken token;
        std::string secret;
    };

    drogon::Task<common::Result<Created>> create(domain::Actor actor,
                                                 CreateDeveloperTokenCommand command) const;

    drogon::Task<common::Result<std::vector<domain::DeveloperToken>>>
    list(domain::Actor actor) const;

    drogon::Task<common::VoidResult> revoke(domain::Actor actor, std::string tokenId) const;

    /// What the token making this request is, for the program holding it.
    struct Description {
        domain::DeveloperToken token;
        std::string displayName;
        int64_t uploadQuotaBytes{0};
        int64_t uploadUsedBytes{0};
    };

    drogon::Task<common::Result<Description>> describe(domain::Actor actor) const;

    /// The claims a request made with this secret runs under. The account's permissions are read
    /// now, and the operator's are left out whoever the account is.
    drogon::Task<common::Result<AccessTokenClaims>> authenticate(std::string secret) const;

    drogon::Task<> sweepFinished() const;

  private:
    const repositories::IDeveloperTokenRepository& tokens_;
    const repositories::IUserRepository& users_;
};

} // namespace launcher::services
