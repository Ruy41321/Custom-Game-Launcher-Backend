#include "domain/DeveloperToken.h"

#include "domain/ValidationRules.h"

namespace launcher::domain {

const char* toString(TokenScope scope) {
    switch (scope) {
    case TokenScope::Read:
        return "read";
    case TokenScope::Profile:
        return "profile";
    case TokenScope::CreateGames:
        return "games.create";
    case TokenScope::EditGames:
        return "games.edit";
    case TokenScope::Visibility:
        return "games.visibility";
    case TokenScope::Media:
        return "media";
    case TokenScope::Devlog:
        return "devlog";
    case TokenScope::UploadBuilds:
        return "builds.upload";
    case TokenScope::PublishVersions:
        return "versions.publish";
    case TokenScope::Delete:
        break;
    }
    return "delete";
}

std::optional<TokenScope> parseTokenScope(std::string_view name) {
    for (const auto scope : ALL_TOKEN_SCOPES) {
        if (name == toString(scope)) {
            return scope;
        }
    }
    return std::nullopt;
}

common::Error tokenScopeMissing(TokenScope scope) {
    return {common::ErrorCode::Forbidden,
            std::string("this developer token does not have the scope ") + toString(scope),
            rules::TOKEN_SCOPE_MISSING,
            {toString(scope)}};
}

common::VoidResult validateTokenName(std::string_view name) {
    if (name.empty()) {
        return common::VoidResult::failure(
            common::invalidInput("name must not be empty", rules::TOKEN_NAME_REQUIRED));
    }
    // Bytes, as every other limit here. The database counts characters, which is never more.
    if (name.size() > MAX_TOKEN_NAME_LENGTH) {
        return common::VoidResult::failure(common::invalidInput(
            "name must be at most " + std::to_string(MAX_TOKEN_NAME_LENGTH) + " characters",
            rules::TOKEN_NAME_TOO_LONG,
            {std::to_string(MAX_TOKEN_NAME_LENGTH)}));
    }
    return common::VoidResult::success();
}

} // namespace launcher::domain
