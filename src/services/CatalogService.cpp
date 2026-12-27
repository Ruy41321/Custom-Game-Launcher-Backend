#include "services/CatalogService.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <utility>

#include "common/Logging.h"
#include "domain/GameTag.h"
#include "domain/Role.h"
#include "domain/TokenAudit.h"
#include "domain/Validation.h"
#include "domain/ValidationRules.h"

namespace launcher::services {
namespace {

using common::ErrorCode;
using common::invalidInput;
using common::Result;
using common::VoidResult;
using domain::Actor;
using domain::Game;

/// A draft is invisible to everybody but its publisher, and "invisible" means Not Found
/// rather than Forbidden: an unreleased title should not be discoverable by probing ids.
constexpr const char* NO_SUCH_GAME = "no such game";

constexpr const char* NOT_YOURS = "this game belongs to another publisher";

constexpr const char* NO_SUCH_BUILD = "no such build";

constexpr const char* NO_SUCH_VERSION = "no such version";

bool isVisibleTo(const Game& game, const Actor& actor) {
    return domain::mayViewGame(game, actor);
}

bool mayEdit(const Game& game, const Actor& actor) {
    return domain::mayEditGame(game, actor);
}

/// The rule is passed rather than derived from `field`, because turning `releaseNotes` into
/// `release_notes_too_long` by string surgery would put the wire contract at the mercy of a
/// C++ identifier somebody renames.
VoidResult
checkLength(std::string_view value, std::size_t limit, const char* field, const char* rule) {
    if (value.size() > limit) {
        return VoidResult::failure(invalidInput(std::string(field) + " must be at most " +
                                                    std::to_string(limit) + " characters",
                                                rule,
                                                {std::to_string(limit)}));
    }
    return VoidResult::success();
}

VoidResult checkTitle(std::string_view title) {
    if (title.empty()) {
        return VoidResult::failure(
            invalidInput("title must not be empty", domain::rules::TITLE_REQUIRED));
    }
    return checkLength(title, domain::MAX_TITLE_LENGTH, "title", domain::rules::TITLE_TOO_LONG);
}

VoidResult checkOptionalDate(const std::string& date) {
    if (date.empty()) {
        return VoidResult::success();
    }
    return domain::validateReleaseDate(date);
}

using domain::TokenScope;

namespace actions = domain::auditActions;
namespace entities = domain::auditEntities;

/// Which fields a change names, for the audit entry. The values are on the game itself, and a
/// description is no use in a log.
std::string changedFields(const domain::GameUpdate& changes) {
    std::string fields;
    const auto add = [&fields](bool present, const char* name) {
        if (present) {
            fields += fields.empty() ? name : std::string(",") + name;
        }
    };
    add(changes.title.has_value(), "title");
    add(changes.summary.has_value(), "summary");
    add(changes.description.has_value(), "description");
    add(changes.releaseDate.has_value(), "releaseDate");
    add(changes.visibility.has_value(), "visibility");
    add(changes.category.has_value(), "category");
    add(changes.tags.has_value(), "tags");
    return fields;
}

repositories::GameQuery clamped(repositories::GameQuery query) {
    query.limit = std::clamp(query.limit, 1, repositories::MAX_GAME_PAGE_SIZE);
    query.offset = std::max(query.offset, 0);
    return query;
}

} // namespace

CatalogService::CatalogService(const repositories::IGameRepository& games,
                               const repositories::IGameVersionRepository& versions,
                               const repositories::IBuildRepository& builds,
                               const repositories::ILibraryRepository& library,
                               const repositories::IMediaRepository& media,
                               MediaReclaimer artwork)
    : games_(games),
      versions_(versions),
      builds_(builds),
      library_(library),
      media_(media),
      artwork_(std::move(artwork)) {}

drogon::Task<Result<Game>> CatalogService::createGame(Actor actor,
                                                      CreateGameCommand command) const {
    if (!actor.can(domain::permissions::GAME_PUBLISH)) {
        co_return Result<Game>::failure(ErrorCode::Forbidden, "you cannot publish games");
    }

    if (!actor.allows(TokenScope::CreateGames)) {
        co_return Result<Game>::failure(domain::tokenScopeMissing(TokenScope::CreateGames));
    }
    // Creating a game already public would be the way round the visibility scope.
    if (command.visibility != domain::GameVisibility::Draft &&
        !actor.allows(TokenScope::Visibility)) {
        co_return Result<Game>::failure(domain::tokenScopeMissing(TokenScope::Visibility));
    }

    domain::NewGame game;
    game.title = domain::trim(command.title);
    game.summary = domain::trim(command.summary);
    game.description = command.description;
    game.releaseDate = domain::trim(command.releaseDate);
    game.visibility = command.visibility;
    game.category = command.category;
    game.publisherUserId = actor.userId;
    game.slug = domain::trim(command.slug);

    if (auto check = checkTitle(game.title); !check.ok()) {
        co_return Result<Game>::failure(check.error());
    }
    if (auto check = checkLength(
            game.summary, domain::MAX_SUMMARY_LENGTH, "summary", domain::rules::SUMMARY_TOO_LONG);
        !check.ok()) {
        co_return Result<Game>::failure(check.error());
    }
    if (auto check = checkLength(game.description,
                                 domain::MAX_DESCRIPTION_LENGTH,
                                 "description",
                                 domain::rules::DESCRIPTION_TOO_LONG);
        !check.ok()) {
        co_return Result<Game>::failure(check.error());
    }
    if (auto check = checkOptionalDate(game.releaseDate); !check.ok()) {
        co_return Result<Game>::failure(check.error());
    }

    auto tags = domain::validateGameTags(std::move(command.tags));
    if (!tags.ok()) {
        co_return Result<Game>::failure(tags.error());
    }
    game.tags = std::move(tags).value();

    if (game.slug.empty()) {
        game.slug = domain::slugify(game.title);
    }
    if (auto check = domain::validateSlug(game.slug); !check.ok()) {
        co_return Result<Game>::failure(check.error());
    }

    if (actor.token.has_value() && !actor.token->allGames) {
        game.grantToTokenId = actor.token->id;
    }
    game.audit =
        domain::tokenAudit(actor,
                           actions::GAME_CREATED,
                           entities::GAME,
                           {{"title", game.title}, {"visibility", toString(game.visibility)}});

    auto created = co_await games_.create(std::move(game));
    if (created.ok()) {
        spdlog::info("created game id={} publisher={}",
                     common::escapeJson(created.value().id),
                     common::escapeJson(actor.userId));
    }
    co_return created;
}

drogon::Task<Result<Game>>
CatalogService::updateGame(Actor actor, std::string gameId, domain::GameUpdate changes) const {
    auto existing = co_await editableGame(actor, gameId);
    if (!existing.ok()) {
        co_return existing;
    }
    if (changes.empty()) {
        co_return existing;
    }

    if (changes.visibility.has_value() && !actor.allows(TokenScope::Visibility)) {
        co_return Result<Game>::failure(domain::tokenScopeMissing(TokenScope::Visibility));
    }
    const bool changesDetails = changes.title || changes.summary || changes.description ||
                                changes.releaseDate || changes.category || changes.tags;
    if (changesDetails && !actor.allows(TokenScope::EditGames)) {
        co_return Result<Game>::failure(domain::tokenScopeMissing(TokenScope::EditGames));
    }

    if (changes.title.has_value()) {
        changes.title = domain::trim(*changes.title);
        if (auto check = checkTitle(*changes.title); !check.ok()) {
            co_return Result<Game>::failure(check.error());
        }
    }
    if (changes.summary.has_value()) {
        if (auto check = checkLength(*changes.summary,
                                     domain::MAX_SUMMARY_LENGTH,
                                     "summary",
                                     domain::rules::SUMMARY_TOO_LONG);
            !check.ok()) {
            co_return Result<Game>::failure(check.error());
        }
    }
    if (changes.description.has_value()) {
        if (auto check = checkLength(*changes.description,
                                     domain::MAX_DESCRIPTION_LENGTH,
                                     "description",
                                     domain::rules::DESCRIPTION_TOO_LONG);
            !check.ok()) {
            co_return Result<Game>::failure(check.error());
        }
    }
    if (changes.releaseDate.has_value()) {
        changes.releaseDate = domain::trim(*changes.releaseDate);
        if (auto check = checkOptionalDate(*changes.releaseDate); !check.ok()) {
            co_return Result<Game>::failure(check.error());
        }
    }

    if (changes.tags.has_value()) {
        auto tags = domain::validateGameTags(std::move(*changes.tags));
        if (!tags.ok()) {
            co_return Result<Game>::failure(tags.error());
        }
        changes.tags = std::move(tags).value();
    }

    std::vector<domain::AuditField> recorded{{"fields", changedFields(changes)}};
    if (changes.visibility.has_value()) {
        recorded.emplace_back("visibility", toString(*changes.visibility));
    }
    changes.audit =
        domain::tokenAudit(actor, actions::GAME_UPDATED, entities::GAME, std::move(recorded));

    auto updated = co_await games_.update(existing.value().id, std::move(changes));
    if (!updated.has_value()) {
        co_return Result<Game>::failure(ErrorCode::NotFound, NO_SUCH_GAME);
    }
    co_return Result<Game>::success(std::move(*updated));
}

drogon::Task<Result<Game>>
CatalogService::setFeatured(Actor actor, std::string idOrSlug, bool featured) const {
    auto game = co_await visibleGame(actor, std::move(idOrSlug));
    if (!game.ok()) {
        co_return game;
    }
    if (!actor.managesAnyGame()) {
        co_return Result<Game>::failure(ErrorCode::Forbidden,
                                        "only an operator chooses the featured games");
    }
    if (featured && game.value().visibility != domain::GameVisibility::Public) {
        co_return Result<Game>::failure(ErrorCode::Conflict, "only a public game can be featured");
    }

    domain::NewAuditEntry audit;
    audit.actorUserId = actor.userId;
    audit.action =
        featured ? domain::auditActions::GAME_FEATURED : domain::auditActions::GAME_UNFEATURED;
    audit.entityType = domain::auditEntities::GAME;
    audit.metadata = {{"title", game.value().title}};
    co_await games_.setFeatured(game.value().id, featured, std::move(audit));

    Game changed = game.value();
    changed.featured = featured;
    co_return Result<Game>::success(std::move(changed));
}

drogon::Task<Result<Game>> CatalogService::visibleGame(Actor actor, std::string idOrSlug) const {
    // A slug and a uuid are told apart by shape, so one route serves both without the client
    // having to say which it holds.
    auto game = domain::isUuid(idOrSlug) ? co_await games_.findById(idOrSlug)
                                         : co_await games_.findBySlug(idOrSlug);

    if (!game.has_value() || !isVisibleTo(*game, actor)) {
        co_return Result<Game>::failure(ErrorCode::NotFound, NO_SUCH_GAME);
    }
    co_return Result<Game>::success(std::move(*game));
}

drogon::Task<Result<Game>> CatalogService::editableGame(Actor actor, std::string gameId) const {
    auto game = co_await visibleGame(actor, gameId);
    if (!game.ok()) {
        co_return game;
    }
    if (!mayEdit(game.value(), actor)) {
        co_return Result<Game>::failure(ErrorCode::Forbidden, NOT_YOURS);
    }
    co_return game;
}

drogon::Task<Result<domain::GameDetail>>
CatalogService::gameDetail(Actor actor, std::string idOrSlug, bool includeAndroid) const {
    if (!actor.can(domain::permissions::GAME_READ)) {
        co_return Result<domain::GameDetail>::failure(ErrorCode::Forbidden,
                                                      "you cannot browse the catalog");
    }

    auto found = co_await visibleGame(actor, idOrSlug);
    if (!found.ok()) {
        co_return Result<domain::GameDetail>::failure(found.error());
    }

    domain::GameDetail detail;
    detail.game = std::move(found).value();

    // A publisher sees their own unpublished versions; everybody else sees the released ones.
    const bool includeUnpublished = mayEdit(detail.game, actor);
    detail.versions = co_await versions_.listForGame(detail.game.id, includeUnpublished);

    std::vector<std::string> versionIds;
    versionIds.reserve(detail.versions.size());
    for (const auto& version : detail.versions) {
        versionIds.push_back(version.id);
    }
    detail.builds = co_await builds_.listForVersions(std::move(versionIds));
    if (!includeUnpublished) {
        // What a publisher is about to put in a build's place is nobody else's business yet.
        std::erase_if(detail.builds,
                      [](const domain::Build& build) { return !build.replacesBuildId.empty(); });
    }
    if (!includeAndroid) {
        std::erase_if(detail.builds, [](const domain::Build& build) {
            return build.platform == domain::BuildPlatform::Android;
        });
    }
    detail.media = co_await media_.listForGame(detail.game.id);

    detail.inLibrary = co_await library_.contains(actor.userId, detail.game.id);
    co_return Result<domain::GameDetail>::success(std::move(detail));
}

drogon::Task<Result<repositories::GamePage>>
CatalogService::explore(Actor actor, repositories::GameQuery query) const {
    if (!actor.can(domain::permissions::GAME_READ)) {
        co_return Result<repositories::GamePage>::failure(ErrorCode::Forbidden,
                                                          "you cannot browse the catalog");
    }

    // Explore never shows drafts, whoever is asking and whatever the request said.
    query = clamped(std::move(query));
    query.includeUnpublished = false;
    query.publisherUserId.clear();

    co_return Result<repositories::GamePage>::success(co_await games_.search(std::move(query)));
}

drogon::Task<Result<repositories::GamePage>>
CatalogService::publishedByActor(Actor actor, repositories::GameQuery query) const {
    if (!actor.can(domain::permissions::GAME_PUBLISH)) {
        co_return Result<repositories::GamePage>::failure(ErrorCode::Forbidden,
                                                          "you cannot publish games");
    }

    query = clamped(std::move(query));
    query.includeUnpublished = true;
    query.publisherUserId = actor.userId;
    if (actor.token.has_value() && !actor.token->allGames) {
        query.gameIds = actor.token->gameIds;
    }

    co_return Result<repositories::GamePage>::success(co_await games_.search(std::move(query)));
}

drogon::Task<Result<domain::GameVersion>>
CatalogService::createVersion(Actor actor, std::string gameId, CreateVersionCommand command) const {
    if (!actor.can(domain::permissions::GAME_PUBLISH)) {
        co_return Result<domain::GameVersion>::failure(ErrorCode::Forbidden,
                                                       "you cannot publish games");
    }

    auto game = co_await editableGame(actor, gameId);
    if (!game.ok()) {
        co_return Result<domain::GameVersion>::failure(game.error());
    }

    if (!actor.allows(TokenScope::UploadBuilds)) {
        co_return Result<domain::GameVersion>::failure(
            domain::tokenScopeMissing(TokenScope::UploadBuilds));
    }
    if (command.publish && !actor.allows(TokenScope::PublishVersions)) {
        co_return Result<domain::GameVersion>::failure(
            domain::tokenScopeMissing(TokenScope::PublishVersions));
    }

    auto parsed = domain::parseSemver(command.semver);
    if (!parsed.ok()) {
        co_return Result<domain::GameVersion>::failure(parsed.error());
    }
    if (auto check = checkLength(command.releaseNotes,
                                 domain::MAX_RELEASE_NOTES_LENGTH,
                                 "releaseNotes",
                                 domain::rules::RELEASE_NOTES_TOO_LONG);
        !check.ok()) {
        co_return Result<domain::GameVersion>::failure(check.error());
    }

    domain::NewGameVersion version;
    version.gameId = game.value().id;
    version.version = std::move(parsed).value();
    version.stage = command.stage;
    version.releaseNotes = command.releaseNotes;
    version.publish = command.publish;
    version.audit = domain::tokenAudit(actor,
                                       actions::VERSION_CREATED,
                                       entities::VERSION,
                                       {{"gameId", version.gameId},
                                        {"semver", version.version.text},
                                        {"published", command.publish ? "true" : "false"}});

    co_return co_await versions_.create(std::move(version));
}

drogon::Task<Result<domain::GameVersion>>
CatalogService::updateVersion(Actor actor,
                              std::string gameId,
                              std::string versionId,
                              domain::GameVersionUpdate changes) const {
    if (!actor.can(domain::permissions::GAME_PUBLISH)) {
        co_return Result<domain::GameVersion>::failure(ErrorCode::Forbidden,
                                                       "you cannot publish games");
    }

    auto game = co_await editableGame(actor, gameId);
    if (!game.ok()) {
        co_return Result<domain::GameVersion>::failure(game.error());
    }

    if (!domain::isUuid(versionId)) {
        co_return Result<domain::GameVersion>::failure(ErrorCode::NotFound, NO_SUCH_VERSION);
    }

    const auto existing = co_await versions_.findById(versionId);
    // The same check `createBuild` makes, for the same reason: pairing somebody else's version
    // with a game you do own must not reach it.
    if (!existing.has_value() || existing->gameId != game.value().id) {
        co_return Result<domain::GameVersion>::failure(ErrorCode::NotFound, NO_SUCH_VERSION);
    }

    if (changes.empty()) {
        co_return Result<domain::GameVersion>::success(*existing);
    }

    // What players already see is changed with the scope that decides what players see.
    const bool isPublished = !existing->publishedAt.empty();
    if ((changes.published.has_value() || isPublished) &&
        !actor.allows(TokenScope::PublishVersions)) {
        co_return Result<domain::GameVersion>::failure(
            domain::tokenScopeMissing(TokenScope::PublishVersions));
    }
    if (!isPublished && (changes.stage || changes.releaseNotes) &&
        !actor.allows(TokenScope::UploadBuilds)) {
        co_return Result<domain::GameVersion>::failure(
            domain::tokenScopeMissing(TokenScope::UploadBuilds));
    }

    if (changes.releaseNotes.has_value()) {
        if (auto check = checkLength(*changes.releaseNotes,
                                     domain::MAX_RELEASE_NOTES_LENGTH,
                                     "releaseNotes",
                                     domain::rules::RELEASE_NOTES_TOO_LONG);
            !check.ok()) {
            co_return Result<domain::GameVersion>::failure(check.error());
        }
    }

    std::vector<domain::AuditField> recorded{{"gameId", game.value().id},
                                             {"semver", existing->semver}};
    if (changes.published.has_value()) {
        recorded.emplace_back("published", *changes.published ? "true" : "false");
    }
    changes.audit =
        domain::tokenAudit(actor, actions::VERSION_UPDATED, entities::VERSION, std::move(recorded));

    auto updated = co_await versions_.update(versionId, std::move(changes));
    if (!updated.has_value()) {
        co_return Result<domain::GameVersion>::failure(ErrorCode::NotFound, NO_SUCH_VERSION);
    }
    co_return Result<domain::GameVersion>::success(std::move(*updated));
}

drogon::Task<Result<domain::Build>>
CatalogService::createBuild(Actor actor, std::string gameId, CreateBuildCommand command) const {
    if (!actor.can(domain::permissions::BUILD_UPLOAD)) {
        co_return Result<domain::Build>::failure(ErrorCode::Forbidden, "you cannot upload builds");
    }

    auto game = co_await editableGame(actor, gameId);
    if (!game.ok()) {
        co_return Result<domain::Build>::failure(game.error());
    }

    if (!domain::isUuid(command.versionId)) {
        co_return Result<domain::Build>::failure(ErrorCode::NotFound, "no such version");
    }

    const auto version = co_await versions_.findById(command.versionId);
    // Checking that the version belongs to *this* game stops a caller from hanging a build off
    // somebody else's version by pairing it with a game they do own.
    if (!version.has_value() || version->gameId != game.value().id) {
        co_return Result<domain::Build>::failure(ErrorCode::NotFound, "no such version");
    }

    if (!actor.allows(TokenScope::UploadBuilds)) {
        co_return Result<domain::Build>::failure(
            domain::tokenScopeMissing(TokenScope::UploadBuilds));
    }
    // A build under a published version is live the moment it is finished, so without this the
    // upload scope would be a way to publish.
    if (!version->publishedAt.empty() && !actor.allows(TokenScope::PublishVersions)) {
        co_return Result<domain::Build>::failure(
            domain::tokenScopeMissing(TokenScope::PublishVersions));
    }

    // An APK covering several architectures is still one file and is published as arm64, which is
    // what every current phone runs. A second Android build per version would leave the client
    // choosing between two files with the same package.
    if (command.platform == domain::BuildPlatform::Android &&
        command.architecture != domain::BuildArchitecture::Arm64) {
        co_return Result<domain::Build>::failure(ErrorCode::InvalidInput,
                                                 "an android build must be arm64");
    }

    command.name = domain::trim(command.name);
    if (auto check = checkLength(command.name,
                                 domain::MAX_BUILD_NAME_LENGTH,
                                 "name",
                                 domain::rules::BUILD_NAME_TOO_LONG);
        !check.ok()) {
        co_return Result<domain::Build>::failure(check.error());
    }

    domain::NewBuild build;
    build.gameVersionId = version->id;
    build.name = std::move(command.name);
    build.platform = command.platform;
    build.architecture = command.architecture;

    build.audit = domain::tokenAudit(actor,
                                     actions::BUILD_CREATED,
                                     entities::BUILD,
                                     {{"gameId", game.value().id},
                                      {"semver", version->semver},
                                      {"platform", toString(build.platform)},
                                      {"replacement", command.replace ? "true" : "false"}});

    if (command.replace) {
        co_return co_await builds_.createReplacement(std::move(build));
    }
    co_return co_await builds_.create(std::move(build));
}

drogon::Task<VoidResult> CatalogService::deleteBuild(Actor actor, std::string buildId) const {
    if (!domain::isUuid(buildId)) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_BUILD);
    }

    const auto ownership = co_await builds_.findOwnership(buildId);
    // The same two questions the upload and download sides ask, from the same place, so this
    // route cannot disagree with them about who may see a draft's builds.
    if (!ownership.has_value() || !domain::mayReadBuild(*ownership, actor)) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_BUILD);
    }
    if (!domain::mayPublishBuild(*ownership, actor)) {
        co_return VoidResult::failure(ErrorCode::Forbidden, NOT_YOURS);
    }

    // An unfinished build is an upload, and whoever may start one may give it up.
    const bool isUpload = ownership->status != domain::BuildStatus::Ready;
    if (!actor.allows(TokenScope::Delete) &&
        !(isUpload && actor.allows(TokenScope::UploadBuilds))) {
        co_return VoidResult::failure(domain::tokenScopeMissing(TokenScope::Delete));
    }

    auto audit = domain::tokenAudit(actor,
                                    actions::BUILD_DELETED,
                                    entities::BUILD,
                                    {{"gameId", ownership->gameId},
                                     {"versionId", ownership->gameVersionId},
                                     {"platform", toString(ownership->platform)}});
    if (!co_await builds_.remove(buildId, std::move(audit))) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_BUILD);
    }
    co_return VoidResult::success();
}

drogon::Task<VoidResult>
CatalogService::deleteVersion(Actor actor, std::string gameId, std::string versionId) const {
    auto game = co_await editableGame(actor, gameId);
    if (!game.ok()) {
        co_return VoidResult::failure(game.error());
    }
    if (!domain::isUuid(versionId)) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_VERSION);
    }

    const auto version = co_await versions_.findById(versionId);
    // A version of another game is reported missing rather than refused: the caller was told
    // about a path that does not exist, not about one they may not use.
    if (!version.has_value() || version->gameId != game.value().id) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_VERSION);
    }

    if (!actor.allows(TokenScope::Delete)) {
        co_return VoidResult::failure(domain::tokenScopeMissing(TokenScope::Delete));
    }
    auto audit = domain::tokenAudit(actor,
                                    actions::VERSION_DELETED,
                                    entities::VERSION,
                                    {{"gameId", game.value().id}, {"semver", version->semver}});
    if (!co_await versions_.remove(versionId, std::move(audit))) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_VERSION);
    }
    co_return VoidResult::success();
}

drogon::Task<VoidResult> CatalogService::deleteGame(Actor actor, std::string idOrSlug) const {
    auto game = co_await editableGame(actor, std::move(idOrSlug));
    if (!game.ok()) {
        co_return VoidResult::failure(game.error());
    }

    if (!actor.allows(TokenScope::Delete)) {
        co_return VoidResult::failure(domain::tokenScopeMissing(TokenScope::Delete));
    }

    auto audit = domain::tokenAudit(
        actor, actions::GAME_DELETED, entities::GAME, {{"title", game.value().title}});
    auto removed = co_await games_.remove(game.value().id, std::move(audit));
    // A game that was there a moment ago and is not now was deleted by somebody else holding
    // the same permission. The end state is what was asked for, but reporting it as missing is
    // the honest answer and matches every other delete on this surface.
    if (!removed.has_value()) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_GAME);
    }

    // The rows are gone; the pictures may not be, because two games can share one. The blobs of
    // the builds that went with it are a different question, answered later by the collector.
    co_await artwork_.reclaimAll(std::move(removed->mediaStorageKeys));

    spdlog::info("deleted game id={} by actor={}",
                 common::escapeJson(game.value().id),
                 common::escapeJson(actor.userId));
    co_return VoidResult::success();
}

drogon::Task<VoidResult> CatalogService::addToLibrary(Actor actor, std::string gameId) const {
    if (!actor.can(domain::permissions::LIBRARY_MANAGE)) {
        co_return VoidResult::failure(ErrorCode::Forbidden, "you cannot change your library");
    }

    const auto game = co_await visibleGame(actor, gameId);
    if (!game.ok()) {
        co_return VoidResult::failure(game.error());
    }

    if (!co_await library_.add(actor.userId, game.value().id)) {
        co_return VoidResult::failure(ErrorCode::NotFound, NO_SUCH_GAME);
    }
    co_return VoidResult::success();
}

drogon::Task<VoidResult> CatalogService::removeFromLibrary(Actor actor, std::string gameId) const {
    if (!actor.can(domain::permissions::LIBRARY_MANAGE)) {
        co_return VoidResult::failure(ErrorCode::Forbidden, "you cannot change your library");
    }
    if (!domain::isUuid(gameId)) {
        co_return VoidResult::failure(ErrorCode::NotFound, "that game is not in your library");
    }

    if (!co_await library_.remove(actor.userId, gameId)) {
        co_return VoidResult::failure(ErrorCode::NotFound, "that game is not in your library");
    }
    co_return VoidResult::success();
}

drogon::Task<Result<std::vector<Game>>> CatalogService::library(Actor actor) const {
    if (!actor.can(domain::permissions::LIBRARY_READ)) {
        co_return Result<std::vector<Game>>::failure(ErrorCode::Forbidden,
                                                     "you cannot read your library");
    }
    co_return Result<std::vector<Game>>::success(co_await library_.list(actor.userId));
}

} // namespace launcher::services
