#pragma once

#include <drogon/orm/DbClient.h>

#include "repositories/IBuildRepository.h"
#include "repositories/IGameRepository.h"
#include "repositories/IGameVersionRepository.h"
#include "repositories/ILibraryRepository.h"
#include "repositories/IMediaRepository.h"
#include "repositories/IPatchNoteRepository.h"

namespace launcher::repositories::postgres {

/// PostgreSQL implementations for the catalog: games, versions, builds and libraries.
/// See PgSupport.h for the conventions every repository here follows.

class PgGameRepository : public IGameRepository {
  public:
    explicit PgGameRepository(drogon::orm::DbClientPtr database);

    drogon::Task<std::optional<domain::Game>> findById(std::string id) const override;

    drogon::Task<std::optional<domain::Game>> findBySlug(std::string slug) const override;

    drogon::Task<common::Result<domain::Game>> create(domain::NewGame game) const override;

    drogon::Task<std::optional<domain::Game>> update(std::string id,
                                                     domain::GameUpdate changes) const override;

    drogon::Task<GamePage> search(GameQuery query) const override;

    drogon::Task<>
    setFeatured(std::string id, bool featured, domain::NewAuditEntry audit) const override;

    drogon::Task<std::optional<RemovedGame>>
    remove(std::string id, std::optional<domain::NewAuditEntry> audit) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

class PgGameVersionRepository : public IGameVersionRepository {
  public:
    explicit PgGameVersionRepository(drogon::orm::DbClientPtr database);

    drogon::Task<common::Result<domain::GameVersion>>
    create(domain::NewGameVersion version) const override;

    drogon::Task<std::optional<domain::GameVersion>> findById(std::string id) const override;

    drogon::Task<std::vector<domain::GameVersion>>
    listForGame(std::string gameId, bool includeUnpublished) const override;

    drogon::Task<std::optional<domain::GameVersion>>
    update(std::string id, domain::GameVersionUpdate changes) const override;

    drogon::Task<bool> remove(std::string id,
                              std::optional<domain::NewAuditEntry> audit) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

class PgBuildRepository : public IBuildRepository {
  public:
    explicit PgBuildRepository(drogon::orm::DbClientPtr database);

    drogon::Task<common::Result<domain::Build>> create(domain::NewBuild build) const override;

    drogon::Task<common::Result<domain::Build>>
    createReplacement(domain::NewBuild build) const override;

    drogon::Task<std::optional<domain::Build>> findById(std::string id) const override;

    drogon::Task<std::vector<domain::Build>>
    listForVersions(std::vector<std::string> versionIds) const override;

    drogon::Task<std::optional<domain::BuildOwnership>>
    findOwnership(std::string buildId) const override;

    drogon::Task<std::vector<domain::ManifestEntry>> filesFor(std::string buildId) const override;

    drogon::Task<std::optional<domain::Build>> finalize(std::string buildId,
                                                        FinalizedManifest manifest) const override;

    drogon::Task<std::vector<domain::AndroidRelease>>
    androidReleasesFor(std::string gameId) const override;

    drogon::Task<std::optional<std::string>>
    gameUsingPackage(std::string packageName) const override;

    drogon::Task<bool> markFailed(std::string buildId) const override;

    drogon::Task<bool> remove(std::string buildId,
                              std::optional<domain::NewAuditEntry> audit) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

class PgMediaRepository : public IMediaRepository {
  public:
    explicit PgMediaRepository(drogon::orm::DbClientPtr database);

    drogon::Task<common::Result<Stored>> create(domain::NewGameMedia media) const override;

    drogon::Task<std::vector<domain::GameMedia>> listForGame(std::string gameId) const override;

    drogon::Task<std::optional<domain::GameMedia>> findById(std::string id) const override;

    drogon::Task<std::optional<domain::GameMedia>>
    update(std::string id, domain::GameMediaUpdate changes) const override;

    drogon::Task<std::optional<domain::GameMedia>>
    remove(std::string id, std::optional<domain::NewAuditEntry> audit) const override;

    drogon::Task<int> countForGame(std::string gameId, domain::MediaKind kind) const override;

    drogon::Task<bool> isStorageKeyReferenced(std::string storageKey) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

class PgPatchNoteRepository : public IPatchNoteRepository {
  public:
    explicit PgPatchNoteRepository(drogon::orm::DbClientPtr database);

    drogon::Task<common::Result<domain::PatchNote>>
    create(domain::NewPatchNote note) const override;

    drogon::Task<std::optional<domain::PatchNote>> findById(std::string id) const override;

    drogon::Task<PatchNotePage> search(PatchNoteQuery query) const override;

    drogon::Task<std::optional<domain::PatchNote>>
    update(std::string id, domain::PatchNoteUpdate changes) const override;

    drogon::Task<bool> remove(std::string id,
                              std::optional<domain::NewAuditEntry> audit) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

class PgLibraryRepository : public ILibraryRepository {
  public:
    explicit PgLibraryRepository(drogon::orm::DbClientPtr database);

    drogon::Task<bool> add(std::string userId, std::string gameId) const override;

    drogon::Task<bool> remove(std::string userId, std::string gameId) const override;

    drogon::Task<bool> contains(std::string userId, std::string gameId) const override;

    drogon::Task<std::vector<domain::Game>> list(std::string userId) const override;

  private:
    drogon::orm::DbClientPtr database_;
};

} // namespace launcher::repositories::postgres
