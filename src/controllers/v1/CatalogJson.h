#pragma once

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <json/json.h>

#include <optional>
#include <string>
#include <vector>

#include "domain/Actor.h"
#include "domain/Catalog.h"
#include "domain/Publisher.h"
#include "repositories/IGameRepository.h"
#include "repositories/IPatchNoteRepository.h"

namespace launcher::controllers::v1 {

/// The actor behind a request, built from the claims JwtAuthFilter published. Throws when the
/// route is missing its authentication filter, which is a wiring bug rather than a runtime
/// condition.
domain::Actor actorOf(const drogon::HttpRequestPtr& request);

drogon::HttpResponsePtr jsonResponse(const drogon::HttpRequestPtr& request,
                                     const Json::Value& body,
                                     drogon::HttpStatusCode status = drogon::k200OK);

/// A 204 carrying the request id, for the routes whose answer is that there is nothing left
/// to say. Shared so a deletion does not have to hand-assemble a response and forget the
/// header every other route sets.
drogon::HttpResponsePtr noContentResponse(const drogon::HttpRequestPtr& request);

Json::Value gameToJson(const domain::Game& game);

Json::Value publisherToJson(const domain::PublisherProfile& profile);

Json::Value mediaToJson(const domain::GameMedia& media);

Json::Value versionToJson(const domain::GameVersion& version);

Json::Value buildToJson(const domain::Build& build);

Json::Value patchNoteToJson(const domain::PatchNote& note);

Json::Value patchNotePageToJson(const repositories::PatchNotePage& page, int limit, int offset);

Json::Value gameDetailToJson(const domain::GameDetail& detail);

Json::Value gamePageToJson(const repositories::GamePage& page, int limit, int offset);

/// Reads `search`, `sort`, `page` and `pageSize` from the query string. Unknown sort keys fall
/// back to the default rather than failing: a stale client should still get a catalog.
///
/// `category` is `game`, `other` or `all`. Absent, it means `whenUnasked`, which is where Explore
/// differs from every other list.
repositories::GameQuery gameQueryOf(const drogon::HttpRequestPtr& request,
                                    std::optional<domain::GameCategory> whenUnasked = std::nullopt);

} // namespace launcher::controllers::v1
