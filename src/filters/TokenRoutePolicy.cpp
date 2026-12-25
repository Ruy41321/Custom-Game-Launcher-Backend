#include "filters/TokenRoutePolicy.h"

#include <algorithm>

#include "domain/ValidationRules.h"

namespace launcher::filters {

const std::vector<TokenRoute>& tokenRoutes() {
    using domain::TokenScope;
    using drogon::Delete;
    using drogon::Get;
    using drogon::Patch;
    using drogon::Post;

    static const std::vector<TokenRoute> routes{
        {Get, "/api/v1/me/token", {}},

        {Get, "/api/v1/me/games", {TokenScope::Read}},
        {Get, "/api/v1/games/{1}", {TokenScope::Read}},
        {Get, "/api/v1/games/{1}/media", {TokenScope::Read}},
        {Get, "/api/v1/games/{1}/patch-notes", {TokenScope::Read}},
        {Get, "/api/v1/builds/{1}/manifest", {TokenScope::Read}},
        {Get, "/api/v1/me/profile", {TokenScope::Read}},

        {Patch, "/api/v1/me/profile", {TokenScope::Profile}},
        {Post, "/api/v1/me/avatar", {TokenScope::Profile}},
        {Delete, "/api/v1/me/avatar", {TokenScope::Profile}},

        {Post, "/api/v1/games", {TokenScope::CreateGames}},
        {Patch, "/api/v1/games/{1}", {TokenScope::EditGames, TokenScope::Visibility}},
        {Delete, "/api/v1/games/{1}", {TokenScope::Delete}},

        {Post, "/api/v1/games/{1}/media", {TokenScope::Media}},
        {Patch, "/api/v1/media/{1}", {TokenScope::Media}},
        {Delete, "/api/v1/media/{1}", {TokenScope::Media}},

        {Post, "/api/v1/games/{1}/patch-notes", {TokenScope::Devlog}},
        {Patch, "/api/v1/patch-notes/{1}", {TokenScope::Devlog}},
        {Delete, "/api/v1/patch-notes/{1}", {TokenScope::Devlog}},

        {Post, "/api/v1/games/{1}/versions", {TokenScope::UploadBuilds}},
        {Patch,
         "/api/v1/games/{1}/versions/{2}",
         {TokenScope::UploadBuilds, TokenScope::PublishVersions}},
        {Delete, "/api/v1/games/{1}/versions/{2}", {TokenScope::Delete}},

        {Post, "/api/v1/games/{1}/versions/{2}/builds", {TokenScope::UploadBuilds}},
        {Post, "/api/v1/builds/{1}/blobs/missing", {TokenScope::UploadBuilds}},
        {Post, "/api/v1/builds/{1}/uploads", {TokenScope::UploadBuilds}},
        {Post, "/api/v1/builds/{1}/manifest", {TokenScope::UploadBuilds}},
        {Get, "/api/v1/uploads/{1}", {TokenScope::UploadBuilds}},
        {Patch, "/api/v1/uploads/{1}", {TokenScope::UploadBuilds}},
        {Delete, "/api/v1/uploads/{1}", {TokenScope::UploadBuilds}},
        // An unfinished build is given up with the scope that started it.
        {Delete, "/api/v1/builds/{1}", {TokenScope::Delete, TokenScope::UploadBuilds}},
    };
    return routes;
}

std::optional<common::Error> tokenRouteRefusal(drogon::HttpMethod method,
                                               std::string_view pattern,
                                               const domain::TokenGrant& token) {
    const auto& routes = tokenRoutes();
    const auto route = std::find_if(routes.begin(), routes.end(), [&](const TokenRoute& entry) {
        return entry.method == method && entry.pattern == pattern;
    });

    if (route == routes.end()) {
        return common::Error{common::ErrorCode::Forbidden,
                             "a developer token cannot be used for this",
                             domain::rules::TOKEN_NOT_ACCEPTED};
    }
    if (route->anyOf.empty() ||
        std::any_of(route->anyOf.begin(), route->anyOf.end(), [&](domain::TokenScope scope) {
            return token.has(scope);
        })) {
        return std::nullopt;
    }
    return domain::tokenScopeMissing(route->anyOf.front());
}

} // namespace launcher::filters
