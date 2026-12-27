#pragma once

#include <drogon/orm/DbClient.h>

#include "repositories/IDeveloperTokenRepository.h"

namespace launcher::repositories::postgres {

class PgDeveloperTokenRepository : public IDeveloperTokenRepository {
  public:
    explicit PgDeveloperTokenRepository(drogon::orm::DbClientPtr database);

    drogon::Task<common::Result<domain::DeveloperToken>>
    create(domain::NewDeveloperToken token, domain::NewAuditEntry audit) const override;

    drogon::Task<std::vector<domain::DeveloperToken>>
    listForUser(std::string userId) const override;

    drogon::Task<std::optional<domain::DeveloperToken>> find(std::string userId,
                                                             std::string tokenId) const override;

    drogon::Task<bool>
    revoke(std::string userId, std::string tokenId, domain::NewAuditEntry audit) const override;

    drogon::Task<std::optional<TokenHolder>> authenticate(std::string tokenHash) const override;

    drogon::Task<std::size_t> deleteFinished(int days) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

} // namespace launcher::repositories::postgres
