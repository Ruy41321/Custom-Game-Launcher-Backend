#pragma once

#include <drogon/HttpTypes.h>

#include <optional>
#include <string_view>
#include <vector>

#include "common/Error.h"
#include "domain/DeveloperToken.h"

namespace launcher::filters {

struct TokenRoute {
    drogon::HttpMethod method;
    /// As it is written in `ADD_METHOD_TO`.
    std::string_view pattern;
    /// One of these is enough to get in. Empty means any working token.
    std::vector<domain::TokenScope> anyOf;
};

/// Every route a developer token may use. A route that is not here refuses tokens, which is what
/// keeps the next one somebody adds closed until it is thought about.
///
/// Getting in is not the whole check. Where the answer depends on the request or on the row — a
/// published version, a visibility, a game outside the token's list — the service asks again.
const std::vector<TokenRoute>& tokenRoutes();

/// Why this token may not use this route, or nullopt when it may.
std::optional<common::Error> tokenRouteRefusal(drogon::HttpMethod method,
                                               std::string_view pattern,
                                               const domain::TokenGrant& token);

} // namespace launcher::filters
