#pragma once

#include <drogon/utils/coroutine.h>

#include <optional>
#include <string>
#include <vector>

#include "common/Result.h"
#include "domain/Actor.h"
#include "domain/Catalog.h"
#include "repositories/IBuildRepository.h"
#include "repositories/IGameRepository.h"
#include "repositories/IGameVersionRepository.h"
#include "repositories/ILibraryRepository.h"
#include "repositories/IMediaRepository.h"
#include "services/MediaReclaimer.h"

namespace launcher::services {

struct CreateGameCommand {
    std::string title;
    std::string slug; ///< derived from the title when empty
    std::string summary;
    std::string description;
    std::string releaseDate;
    domain::GameVisibility visibility{domain::GameVisibility::Draft};
    domain::GameCategory category{domain::GameCategory::Game};
    std::vector<std::string> tags;
};

struct CreateVersionCommand {
    std::string semver;
    domain::BuildStage stage{domain::BuildStage::Release};
    std::string releaseNotes;
    bool publish{false};
};

struct CreateBuildCommand {
    std::string versionId;
    std::string name;
    domain::BuildPlatform platform{domain::BuildPlatform::Windows};
    domain::BuildArchitecture architecture{domain::BuildArchitecture::X64};
    /// Take the place of the finished build for this target, once this one is finished.
    bool replace{false};
};

/// The catalog: publishing games and versions, Explore, and the server-side library.
///
/// Every rule here is an authorization rule the client also implements for its own UX. That
/// copy is advisory. This one is the authority, and it is written to hold even when the
/// caller has crafted the request by hand.
class CatalogService {
  public:
    CatalogService(const repositories::IGameRepository& games,
                   const repositories::IGameVersionRepository& versions,
                   const repositories::IBuildRepository& builds,
                   const repositories::ILibraryRepository& library,
                   const repositories::IMediaRepository& media,
                   MediaReclaimer artwork);

    drogon::Task<common::Result<domain::Game>> createGame(domain::Actor actor,
                                                          CreateGameCommand command) const;

    drogon::Task<common::Result<domain::Game>>
    updateGame(domain::Actor actor, std::string gameId, domain::GameUpdate changes) const;

    /// Puts a game forward at the top of Explore, or takes it back. The operator's alone: a
    /// publisher who could feature their own game would, and so would every other one.
    drogon::Task<common::Result<domain::Game>>
    setFeatured(domain::Actor actor, std::string idOrSlug, bool featured) const;

    /// Accepts either a uuid or a slug, so a catalog URL can be human-readable.
    ///
    /// `includeAndroid` is false unless the caller said it knows the platform. Launchers up to
    /// 0.1.0 reject the whole document when a build names a platform they have never heard of,
    /// so one Android build would make a game impossible to open on every PC already installed.
    drogon::Task<common::Result<domain::GameDetail>>
    gameDetail(domain::Actor actor, std::string idOrSlug, bool includeAndroid) const;

    /// Explore. Only published games, whoever is asking.
    drogon::Task<common::Result<repositories::GamePage>>
    explore(domain::Actor actor, repositories::GameQuery query) const;

    /// The publisher's own dashboard, drafts included.
    drogon::Task<common::Result<repositories::GamePage>>
    publishedByActor(domain::Actor actor, repositories::GameQuery query) const;

    drogon::Task<common::Result<domain::GameVersion>>
    createVersion(domain::Actor actor, std::string gameId, CreateVersionCommand command) const;

    /// Changes a version after it exists: its stage, its release notes, and whether it is
    /// published.
    ///
    /// The last one is why this route exists. A version created without "publish now" could
    /// not be published by any route, so a publisher who left the box unticked had no way back
    /// short of deleting the version and its builds and starting again.
    ///
    /// Withdrawing is allowed, and its cost is real: a player who has the game installed stops
    /// being offered the update, and one who has not installed it stops seeing the version at
    /// all. That is the same trade `visibility: draft` already makes for a whole game, and it
    /// is the reversible thing standing next to a delete that is not.
    drogon::Task<common::Result<domain::GameVersion>>
    updateVersion(domain::Actor actor,
                  std::string gameId,
                  std::string versionId,
                  domain::GameVersionUpdate changes) const;

    drogon::Task<common::Result<domain::Build>>
    createBuild(domain::Actor actor, std::string gameId, CreateBuildCommand command) const;

    /// Removes a build and its manifest rows. The blobs it referenced are left to the
    /// collector: another build may share them, and answering that is not this service's job.
    drogon::Task<common::VoidResult> deleteBuild(domain::Actor actor, std::string buildId) const;

    /// Removes a version and, by cascade, every build under it.
    drogon::Task<common::VoidResult>
    deleteVersion(domain::Actor actor, std::string gameId, std::string versionId) const;

    /// Removes a game and everything that hangs off it: versions, builds, manifest rows,
    /// artwork, patch notes, library entries and its download history.
    ///
    /// Allowed even when other accounts hold the game in their library. A library entry is a
    /// bookmark, not a licence, and refusing would let one stranger freeze a publisher's ability
    /// to withdraw their own work. What is already installed keeps working; what stops working
    /// is updating and verifying it, and both answer 404 rather than 403 afterwards, because
    /// from then on there is genuinely no such game.
    drogon::Task<common::VoidResult> deleteGame(domain::Actor actor, std::string idOrSlug) const;

    drogon::Task<common::VoidResult> addToLibrary(domain::Actor actor, std::string gameId) const;

    drogon::Task<common::VoidResult> removeFromLibrary(domain::Actor actor,
                                                       std::string gameId) const;

    drogon::Task<common::Result<std::vector<domain::Game>>> library(domain::Actor actor) const;

    /// Resolves a game the actor is allowed to see, or the reason they are not.
    drogon::Task<common::Result<domain::Game>> visibleGame(domain::Actor actor,
                                                           std::string idOrSlug) const;

  private:
    /// Loads a game the actor is allowed to *modify*. Ownership is checked here rather than in
    /// the controllers so that no route can forget it.
    drogon::Task<common::Result<domain::Game>> editableGame(domain::Actor actor,
                                                            std::string gameId) const;

    const repositories::IGameRepository& games_;
    const repositories::IGameVersionRepository& versions_;
    const repositories::IBuildRepository& builds_;
    const repositories::ILibraryRepository& library_;
    /// Read-only here: the detail page is where a game's artwork is listed, but everything
    /// that *changes* artwork lives in MediaService — except the one case where a game goes and
    /// takes its pictures with it, which is what the reclaimer below is for.
    const repositories::IMediaRepository& media_;
    MediaReclaimer artwork_;
};

} // namespace launcher::services
