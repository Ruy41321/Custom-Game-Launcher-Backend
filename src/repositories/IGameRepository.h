#pragma once

#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "common/Result.h"
#include "domain/AuditEntry.h"
#include "domain/Catalog.h"

namespace launcher::repositories {

/// How the catalog is ordered when a caller does not care to say.
enum class GameSort {
    ReleaseDate, ///< default for both the library and Explore
    Title,
    RecentlyAdded,
    Popular, ///< by how many accounts have downloaded it
};

inline constexpr int DEFAULT_GAME_PAGE_SIZE = 20;
inline constexpr int MAX_GAME_PAGE_SIZE = 100;

struct GameQuery {
    std::string search; ///< matched against the title, empty means all
    GameSort sort{GameSort::ReleaseDate};
    int limit{DEFAULT_GAME_PAGE_SIZE};
    int offset{0};
    /// Restricts the result to one publisher. Empty means every publisher.
    std::string publisherUserId;
    /// Explore only ever shows published games; the publisher's own dashboard sets this so a
    /// draft is visible to the account that owns it.
    bool includeUnpublished{false};
    /// Restricts the result to games with a finished build for this platform under a published
    /// version. Absent means every game.
    std::optional<domain::BuildPlatform> platform;
    /// Absent means every category.
    std::optional<domain::GameCategory> category;
    /// Only games carrying every one of these. Empty means every game.
    std::vector<std::string> tags;
    /// Only what the operator put forward, the latest choice first whatever `sort` says.
    bool onlyFeatured{false};
    /// Only these games. Absent means every game; an empty list means none, which is what a
    /// developer token whose last game was deleted has to see.
    std::optional<std::vector<std::string>> gameIds;
};

struct GamePage {
    std::vector<domain::Game> items;
    int64_t total{0};
};

/// What deleting a game left for the caller to finish.
///
/// Versions, builds, manifest rows, artwork rows, patch notes and library entries all go by
/// cascade, and the blobs those manifests named are the collector's problem one grace period
/// later. Artwork files are not: they are removed at delete time, so the keys the deleted rows
/// held have to come back out of the statement that removed them.
struct RemovedGame {
    std::vector<std::string> mediaStorageKeys;
};

/// Persistence for the catalog. Every parameter is taken by value — a coroutine's reference
/// parameters dangle as soon as it first suspends.
class IGameRepository {
  public:
    virtual ~IGameRepository() = default;

    virtual drogon::Task<std::optional<domain::Game>> findById(std::string id) const = 0;

    virtual drogon::Task<std::optional<domain::Game>> findBySlug(std::string slug) const = 0;

    /// Conflict when the slug is taken. Decided by the unique index rather than a preceding
    /// SELECT, so two simultaneous creations cannot both succeed.
    virtual drogon::Task<common::Result<domain::Game>> create(domain::NewGame game) const = 0;

    /// Nullopt when no game has that id. Absent fields of the update are left untouched.
    virtual drogon::Task<std::optional<domain::Game>> update(std::string id,
                                                             domain::GameUpdate changes) const = 0;

    virtual drogon::Task<GamePage> search(GameQuery query) const = 0;

    /// Writes the audit entry with the change. A game already in that state is left alone and
    /// records nothing.
    virtual drogon::Task<>
    setFeatured(std::string id, bool featured, domain::NewAuditEntry audit) const = 0;

    /// Nullopt when no game has that id, so a second delete is a 404 rather than a success.
    virtual drogon::Task<std::optional<RemovedGame>>
    remove(std::string id, std::optional<domain::NewAuditEntry> audit) const = 0;
};

} // namespace launcher::repositories
