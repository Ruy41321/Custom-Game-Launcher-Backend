#pragma once

#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <string>

#include "common/Result.h"
#include "domain/Actor.h"
#include "domain/Publisher.h"
#include "repositories/IGameRepository.h"
#include "repositories/IPublisherRepository.h"
#include "services/MediaReclaimer.h"
#include "storage/MediaStore.h"

namespace launcher::services {

/// Who publishes here, what they say about themselves, and what they have published.
///
/// An account with nothing public has no page: reading one would otherwise turn an account id
/// into a name for every player on the server.
class PublisherService {
  public:
    PublisherService(const repositories::IPublisherRepository& publishers,
                     const repositories::IGameRepository& games,
                     storage::MediaStore store,
                     MediaReclaimer pictures,
                     int64_t maxPictureBytes);

    drogon::Task<common::Result<repositories::PublisherPage>>
    list(domain::Actor actor, repositories::PublisherQuery query) const;

    drogon::Task<common::Result<domain::PublisherProfile>> find(domain::Actor actor,
                                                                std::string userId) const;

    /// Public products only, for everybody, the publisher included: this is the page others see,
    /// and the dashboard is where drafts are.
    drogon::Task<common::Result<repositories::GamePage>>
    products(domain::Actor actor, std::string userId, repositories::GameQuery query) const;

    drogon::Task<common::Result<domain::PublisherProfile>> own(domain::Actor actor) const;

    drogon::Task<common::Result<domain::PublisherProfile>> setBio(domain::Actor actor,
                                                                  std::string bio) const;

    drogon::Task<common::Result<domain::PublisherProfile>> setAvatar(domain::Actor actor,
                                                                     std::string bytes) const;

    drogon::Task<common::VoidResult> removeAvatar(domain::Actor actor) const;

    /// For an operator, about anybody.
    drogon::Task<common::Result<domain::PublisherProfile>> inspect(domain::Actor actor,
                                                                   std::string userId) const;

    /// Succeeds when there was nothing to remove, so that repeating a lost request is safe.
    drogon::Task<common::VoidResult> clear(domain::Actor actor, std::string userId) const;

  private:
    const repositories::IPublisherRepository& publishers_;
    const repositories::IGameRepository& games_;
    storage::MediaStore store_;
    MediaReclaimer pictures_;
    int64_t maxPictureBytes_;
};

} // namespace launcher::services
