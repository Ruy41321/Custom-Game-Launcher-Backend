#pragma once

#include <drogon/orm/DbClient.h>

#include "repositories/IPublisherRepository.h"

namespace launcher::repositories::postgres {

class PgPublisherRepository : public IPublisherRepository {
  public:
    explicit PgPublisherRepository(drogon::orm::DbClientPtr database);

    drogon::Task<PublisherPage> search(PublisherQuery query) const override;

    drogon::Task<std::optional<domain::PublisherProfile>>
    findById(std::string userId) const override;

    drogon::Task<bool> setBio(std::string userId,
                              std::string bio,
                              std::optional<domain::NewAuditEntry> audit) const override;

    drogon::Task<std::optional<std::string>>
    setAvatar(std::string userId,
              std::string storageKey,
              std::optional<domain::NewAuditEntry> audit) const override;

    drogon::Task<std::optional<std::string>> clear(std::string userId,
                                                   domain::NewAuditEntry audit) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

} // namespace launcher::repositories::postgres
