#pragma once

#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "domain/AuditEntry.h"
#include "domain/Publisher.h"

namespace launcher::repositories {

inline constexpr int DEFAULT_PUBLISHER_PAGE_SIZE = 20;
inline constexpr int MAX_PUBLISHER_PAGE_SIZE = 100;

struct PublisherQuery {
    std::string search; ///< matched against the display name, empty means all
    int limit{DEFAULT_PUBLISHER_PAGE_SIZE};
    int offset{0};
};

struct PublisherPage {
    std::vector<domain::PublisherProfile> items;
    int64_t total{0};
};

/// Every parameter is taken by value: a coroutine's reference parameters dangle as soon as it
/// first suspends.
class IPublisherRepository {
  public:
    virtual ~IPublisherRepository() = default;

    /// Active accounts with at least one public product, by name.
    virtual drogon::Task<PublisherPage> search(PublisherQuery query) const = 0;

    /// Any account at all, product or not. Who may see it is the service's decision.
    virtual drogon::Task<std::optional<domain::PublisherProfile>>
    findById(std::string userId) const = 0;

    /// False when the account is gone or disabled: an access token outlives both for a few
    /// minutes, and must not write a description back onto an erased account.
    virtual drogon::Task<bool> setBio(std::string userId,
                                      std::string bio,
                                      std::optional<domain::NewAuditEntry> audit) const = 0;

    /// Empty removes the picture. Returns the key that was replaced, itself empty when there was
    /// none or when it is the same one; nullopt under the same rule as `setBio`.
    virtual drogon::Task<std::optional<std::string>>
    setAvatar(std::string userId,
              std::string storageKey,
              std::optional<domain::NewAuditEntry> audit) const = 0;

    /// Removes description and picture together with the audit entry, in one statement. Returns
    /// the key the picture held; nullopt when there was no profile, in which case nothing is
    /// recorded either.
    virtual drogon::Task<std::optional<std::string>> clear(std::string userId,
                                                           domain::NewAuditEntry audit) const = 0;
};

} // namespace launcher::repositories
