#include "services/PublisherService.h"

#include <algorithm>
#include <utility>

#include "domain/Media.h"
#include "domain/Role.h"
#include "domain/TokenAudit.h"
#include "domain/Validation.h"

namespace launcher::services {
namespace {

using common::ErrorCode;
using common::Result;
using common::VoidResult;
using domain::Actor;
using domain::PublisherProfile;

using Profile = Result<PublisherProfile>;

namespace permissions = launcher::domain::permissions;

constexpr const char* NO_SUCH_PUBLISHER = "no such publisher";
constexpr const char* CANNOT_BROWSE = "you cannot browse the catalog";
constexpr const char* CANNOT_PUBLISH = "you cannot publish games";
constexpr const char* CANNOT_MANAGE = "you cannot manage accounts";
constexpr const char* NO_SUCH_SESSION = "this session no longer belongs to an account";

/// The profile is the account's, so the account is the entity.
std::optional<domain::NewAuditEntry> profileAudit(const Actor& actor, const char* action) {
    return domain::tokenAudit(actor, action, domain::auditEntities::USER);
}

} // namespace

PublisherService::PublisherService(const repositories::IPublisherRepository& publishers,
                                   const repositories::IGameRepository& games,
                                   storage::MediaStore store,
                                   MediaReclaimer pictures,
                                   int64_t maxPictureBytes)
    : publishers_(publishers),
      games_(games),
      store_(std::move(store)),
      pictures_(std::move(pictures)),
      maxPictureBytes_(maxPictureBytes) {}

drogon::Task<Result<repositories::PublisherPage>>
PublisherService::list(Actor actor, repositories::PublisherQuery query) const {
    using Page = Result<repositories::PublisherPage>;
    if (!actor.can(permissions::GAME_READ)) {
        co_return Page::failure(ErrorCode::Forbidden, CANNOT_BROWSE);
    }
    query.limit = std::clamp(query.limit, 1, repositories::MAX_PUBLISHER_PAGE_SIZE);
    query.offset = std::max(query.offset, 0);
    co_return Page::success(co_await publishers_.search(std::move(query)));
}

drogon::Task<Profile> PublisherService::find(Actor actor, std::string userId) const {
    if (!actor.can(permissions::GAME_READ)) {
        co_return Profile::failure(ErrorCode::Forbidden, CANNOT_BROWSE);
    }
    if (!domain::isUuid(userId)) {
        co_return Profile::failure(ErrorCode::NotFound, NO_SUCH_PUBLISHER);
    }

    auto profile = co_await publishers_.findById(std::move(userId));
    if (!profile.has_value() || !profile->hasProducts()) {
        co_return Profile::failure(ErrorCode::NotFound, NO_SUCH_PUBLISHER);
    }
    co_return Profile::success(std::move(*profile));
}

drogon::Task<Result<repositories::GamePage>>
PublisherService::products(Actor actor, std::string userId, repositories::GameQuery query) const {
    using Page = Result<repositories::GamePage>;
    const auto profile = co_await find(std::move(actor), userId);
    if (!profile.ok()) {
        co_return Page::failure(profile.error());
    }

    query.limit = std::clamp(query.limit, 1, repositories::MAX_GAME_PAGE_SIZE);
    query.offset = std::max(query.offset, 0);
    query.includeUnpublished = false;
    query.publisherUserId = std::move(userId);
    co_return Page::success(co_await games_.search(std::move(query)));
}

drogon::Task<Profile> PublisherService::own(Actor actor) const {
    if (!actor.can(permissions::GAME_PUBLISH)) {
        co_return Profile::failure(ErrorCode::Forbidden, CANNOT_PUBLISH);
    }
    auto profile = co_await publishers_.findById(actor.userId);
    if (!profile.has_value()) {
        co_return Profile::failure(ErrorCode::Unauthenticated, NO_SUCH_SESSION);
    }
    co_return Profile::success(std::move(*profile));
}

drogon::Task<Profile> PublisherService::setBio(Actor actor, std::string bio) const {
    if (!actor.can(permissions::GAME_PUBLISH)) {
        co_return Profile::failure(ErrorCode::Forbidden, CANNOT_PUBLISH);
    }
    bio = domain::trim(bio);
    if (auto check = domain::validateBio(bio); !check.ok()) {
        co_return Profile::failure(check.error());
    }
    auto audit = profileAudit(actor, domain::auditActions::PROFILE_BIO_CHANGED);
    if (!co_await publishers_.setBio(actor.userId, std::move(bio), std::move(audit))) {
        co_return Profile::failure(ErrorCode::Unauthenticated, NO_SUCH_SESSION);
    }
    co_return co_await own(std::move(actor));
}

drogon::Task<Profile> PublisherService::setAvatar(Actor actor, std::string bytes) const {
    if (!actor.can(permissions::GAME_PUBLISH)) {
        co_return Profile::failure(ErrorCode::Forbidden, CANNOT_PUBLISH);
    }
    if (bytes.empty()) {
        co_return Profile::failure(ErrorCode::InvalidInput, "the request body is empty");
    }
    if (static_cast<int64_t>(bytes.size()) > maxPictureBytes_) {
        co_return Profile::failure(ErrorCode::InvalidInput,
                                   "an image must be at most " + std::to_string(maxPictureBytes_) +
                                       " bytes");
    }
    // What the bytes are decides the Content-Type of a public URL, never what was declared.
    const auto format = domain::sniffImageFormat(bytes);
    if (!format.has_value()) {
        co_return Profile::failure(ErrorCode::InvalidInput,
                                   "the body is not a PNG, JPEG or WebP image");
    }

    auto stored = store_.store(bytes, domain::storedFormatOf(*format));
    if (!stored.ok()) {
        co_return Profile::failure(stored.error());
    }

    const auto key = std::move(stored).value();
    auto audit = profileAudit(actor, domain::auditActions::PROFILE_PICTURE_CHANGED);
    const auto replaced = co_await publishers_.setAvatar(actor.userId, key, std::move(audit));
    if (!replaced.has_value()) {
        co_await pictures_.reclaim(key);
        co_return Profile::failure(ErrorCode::Unauthenticated, NO_SUCH_SESSION);
    }
    co_await pictures_.reclaim(*replaced);
    co_return co_await own(std::move(actor));
}

drogon::Task<VoidResult> PublisherService::removeAvatar(Actor actor) const {
    if (!actor.can(permissions::GAME_PUBLISH)) {
        co_return VoidResult::failure(ErrorCode::Forbidden, CANNOT_PUBLISH);
    }
    auto audit = profileAudit(actor, domain::auditActions::PROFILE_PICTURE_CHANGED);
    const auto replaced =
        co_await publishers_.setAvatar(actor.userId, std::string{}, std::move(audit));
    if (!replaced.has_value()) {
        co_return VoidResult::failure(ErrorCode::Unauthenticated, NO_SUCH_SESSION);
    }
    co_await pictures_.reclaim(*replaced);
    co_return VoidResult::success();
}

drogon::Task<Profile> PublisherService::inspect(Actor actor, std::string userId) const {
    if (!actor.can(permissions::ADMIN_USERS_MANAGE)) {
        co_return Profile::failure(ErrorCode::Forbidden, CANNOT_MANAGE);
    }
    if (!domain::isUuid(userId)) {
        co_return Profile::failure(ErrorCode::NotFound, "no such account");
    }
    auto profile = co_await publishers_.findById(std::move(userId));
    if (!profile.has_value()) {
        co_return Profile::failure(ErrorCode::NotFound, "no such account");
    }
    co_return Profile::success(std::move(*profile));
}

drogon::Task<VoidResult> PublisherService::clear(Actor actor, std::string userId) const {
    const auto profile = co_await inspect(actor, userId);
    if (!profile.ok()) {
        co_return VoidResult::failure(profile.error());
    }

    domain::NewAuditEntry audit;
    audit.actorUserId = actor.userId;
    audit.action = domain::auditActions::USER_PROFILE_CLEARED;
    audit.entityType = domain::auditEntities::USER;
    audit.entityId = userId;

    const auto picture = co_await publishers_.clear(userId, std::move(audit));
    if (picture.has_value()) {
        co_await pictures_.reclaim(*picture);
    }
    co_return VoidResult::success();
}

} // namespace launcher::services
