#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/Result.h"
#include "domain/Actor.h"
#include "domain/AndroidBuild.h"
#include "domain/AuditEntry.h"
#include "domain/Media.h"
#include "domain/Semver.h"

namespace launcher::domain {

/// These mirror the PostgreSQL enums created by migration 0001. The wire representation is
/// the same lowercase string in all three places — database, API and client — so there is
/// exactly one spelling to agree on.
enum class GameVisibility { Draft, Unlisted, Public };
/// What a product is. Explore shows games unless asked for more.
enum class GameCategory { Game, Other };
enum class BuildStage { Demo, Alpha, Beta, Release };
enum class BuildPlatform { Windows, Linux, MacOS, Android };
enum class BuildArchitecture { X64, Arm64 };
enum class BuildStatus { Uploading, Ready, Failed };

const char* toString(GameVisibility value);
const char* toString(GameCategory value);
const char* toString(BuildStage value);
const char* toString(BuildPlatform value);
const char* toString(BuildArchitecture value);
const char* toString(BuildStatus value);

std::optional<GameVisibility> parseGameVisibility(std::string_view value);
std::optional<GameCategory> parseGameCategory(std::string_view value);
std::optional<BuildStage> parseBuildStage(std::string_view value);
std::optional<BuildPlatform> parseBuildPlatform(std::string_view value);
std::optional<BuildArchitecture> parseBuildArchitecture(std::string_view value);
std::optional<BuildStatus> parseBuildStatus(std::string_view value);

inline constexpr std::size_t MAX_SLUG_LENGTH = 80;
inline constexpr std::size_t MAX_TITLE_LENGTH = 200;
inline constexpr std::size_t MAX_SUMMARY_LENGTH = 500;
inline constexpr std::size_t MAX_DESCRIPTION_LENGTH = 20000;
inline constexpr std::size_t MAX_RELEASE_NOTES_LENGTH = 20000;
inline constexpr std::size_t MAX_LAUNCH_ARGS_LENGTH = 1000;

/// Mirrors the builds_name_length CHECK of migration 0006. A label, not a description: long
/// enough for "Nightly, with the demo levels" and short enough to sit on one row of a list.
inline constexpr std::size_t MAX_BUILD_NAME_LENGTH = 100;

/// Mirrors the games_slug_format CHECK: lowercase alphanumeric groups joined by single
/// hyphens. The slug is part of every catalog URL, so it must stay path-safe.
common::VoidResult validateSlug(std::string_view slug);

/// Derives a slug from a title. Used when a publisher does not supply one; the result is
/// still validated, so a title with no usable characters is an error rather than a surprise.
std::string slugify(std::string_view title);

/// Accepts an ISO `YYYY-MM-DD` calendar date. Validated here rather than left to PostgreSQL
/// so that a typo is a 422 naming the field instead of a driver error.
common::VoidResult validateReleaseDate(std::string_view date);

struct Game {
    std::string id;
    std::string slug;
    std::string title;
    std::string summary;
    std::string description;
    std::string publisherUserId;
    std::string publisherDisplayName;
    std::string releaseDate; ///< `YYYY-MM-DD`, empty when the publisher has not set one
    GameVisibility visibility{GameVisibility::Draft};
    GameCategory category{GameCategory::Game};
    std::string createdAt;
    std::string updatedAt;
    /// Storage key of the cover image, empty when the publisher has not uploaded one. Carried
    /// on the game itself because Explore needs one picture per card and nothing else; the
    /// full media list is only worth a query on the detail page.
    std::string coverStorageKey;
    /// What this game can be installed on: the platforms of its finished builds under a
    /// published version. Lets a list say "PC only" without asking for every game's detail.
    std::vector<BuildPlatform> platforms;
    /// From the fixed list in GameTag.h, in the publisher's order.
    std::vector<std::string> tags;
    /// Put forward by the operator. Never the publisher's to set.
    bool featured{false};
};

struct NewGame {
    std::string slug;
    std::string title;
    std::string summary;
    std::string description;
    std::string publisherUserId;
    std::string releaseDate;
    GameVisibility visibility{GameVisibility::Draft};
    GameCategory category{GameCategory::Game};
    std::vector<std::string> tags;
    /// The developer token to add this game to, for one limited to a list of games. Without it
    /// the token could create a game and not touch it afterwards.
    std::string grantToTokenId;
    std::optional<NewAuditEntry> audit;
};

/// A partial update. An absent field is left untouched; this is what lets the API expose
/// PATCH semantics without a separate "which fields did you mean" flag per column.
struct GameUpdate {
    std::optional<std::string> title;
    std::optional<std::string> summary;
    std::optional<std::string> description;
    std::optional<std::string> releaseDate; ///< empty string clears the date
    std::optional<GameVisibility> visibility;
    std::optional<GameCategory> category;
    std::optional<std::vector<std::string>> tags; ///< replaces the whole list
    std::optional<NewAuditEntry> audit;           ///< not a field of the game

    bool empty() const {
        return !title && !summary && !description && !releaseDate && !visibility && !category &&
               !tags;
    }
};

/// May see that a game exists. A draft is visible only to its publisher and to an operator,
/// and to everybody else it is reported missing rather than forbidden — a 403 would confirm
/// an unreleased title exists.
bool mayViewGame(const Game& game, const Actor& actor);

/// May change a game and everything hanging off it: versions, builds, artwork, patch notes.
///
/// Here rather than in a service for the reason D26 gives about builds: more than one service
/// now asks this question, and two copies of an authorization rule is one copy too many.
bool mayEditGame(const Game& game, const Actor& actor);

struct GameVersion {
    std::string id;
    std::string gameId;
    std::string semver;
    int versionMajor{0};
    int versionMinor{0};
    int versionPatch{0};
    BuildStage stage{BuildStage::Release};
    std::string releaseNotes;
    std::string publishedAt; ///< empty while the version is still a draft
    std::string createdAt;
};

struct NewGameVersion {
    std::string gameId;
    Semver version;
    BuildStage stage{BuildStage::Release};
    std::string releaseNotes;
    bool publish{false};
    std::optional<NewAuditEntry> audit;
};

/// A partial update to a version, the same shape `GameUpdate` has for a game: an absent field
/// is left alone.
///
/// `published` is the field this type exists for. A version created without it could not be
/// published afterwards by any route — the repository has been able to do it since migration
/// 0001 and nothing ever asked — so "publish it now" was a decision a publisher got exactly one
/// chance to make, at the moment they had least information. It goes both ways: withdrawing a
/// version is the reversible thing next to deleting it, which is what somebody who published by
/// mistake actually wants. What that costs is stated where it is done — see
/// `CatalogService::updateVersion`.
struct GameVersionUpdate {
    std::optional<BuildStage> stage;
    std::optional<std::string> releaseNotes;
    std::optional<bool> published;
    std::optional<NewAuditEntry> audit; ///< not a field of the version

    bool empty() const { return !stage && !releaseNotes && !published; }
};

struct Build {
    std::string id;
    std::string gameVersionId;
    /// The publisher's own label, empty when they did not give one. Not an identifier: two
    /// builds of one version may share a name, and migration 0006 says why.
    std::string name;
    BuildPlatform platform{BuildPlatform::Windows};
    BuildArchitecture architecture{BuildArchitecture::X64};
    BuildStatus status{BuildStatus::Uploading};
    std::string manifestSha256;
    int64_t totalSizeBytes{0};
    int32_t fileCount{0};
    std::string entrypointRelativePath;
    std::string defaultLaunchArgs;
    std::string createdAt;
    std::string readyAt;
    /// Present on a finished Android build and on nothing else.
    std::optional<AndroidPackage> android;
    /// On an unfinished build that will take another one's place: that one's id.
    std::string replacesBuildId;
};

struct NewBuild {
    std::string gameVersionId;
    std::string name;
    BuildPlatform platform{BuildPlatform::Windows};
    BuildArchitecture architecture{BuildArchitecture::X64};
    std::optional<NewAuditEntry> audit;
};

/// Everything an authorization check needs about a build, resolved in one query so services
/// never walk build → version → game themselves.
struct BuildOwnership {
    std::string buildId;
    BuildPlatform platform{BuildPlatform::Windows};
    std::string gameVersionId;
    std::string gameId;
    std::string publisherUserId;
    GameVisibility visibility{GameVisibility::Draft};
    BuildStatus status{BuildStatus::Uploading};
    int versionMajor{0};
    int versionMinor{0};
    int versionPatch{0};
    /// Whether the version this build hangs off has been published. It is here because
    /// authorization needs it: a public game may perfectly well carry a version nobody has
    /// released yet, and without this the check could only ask about the game. The default is
    /// the closed one, so a query that forgets to select it refuses rather than admits.
    bool versionPublished{false};
    /// Set while this build is an unfinished replacement for another.
    std::string replacesBuildId;
};

/// May act on a build as its publisher: its owner, or an operator who manages any game.
///
/// Here rather than in a service because both halves of the build lifecycle ask the same
/// question — the upload side to decide who may publish, the download side to decide who may
/// see a draft — and two copies of an authorization rule is one copy too many.
bool mayPublishBuild(const BuildOwnership& ownership, const Actor& actor);

/// May see that a build exists at all. A build is readable when its game is not a draft **and**
/// its version has been published; either half missing makes it the publisher's alone. To
/// everyone else the build is reported missing rather than forbidden: a 403 would confirm it
/// exists, and "there is an unpublished 2.0" is exactly what a refusal must not say.
///
/// The version half was absent until 2026-08-17 (D62), which meant a version created and never
/// published was downloadable by anybody who could name one of its builds — `gameDetail`
/// filtered those versions out of the listing while the download path never asked.
bool mayReadBuild(const BuildOwnership& ownership, const Actor& actor);

/// A game together with the versions and builds a particular caller is allowed to see.
struct GameDetail {
    Game game;
    std::vector<GameVersion> versions;
    std::vector<Build> builds;
    std::vector<GameMedia> media;
    bool inLibrary{false};
};

} // namespace launcher::domain
