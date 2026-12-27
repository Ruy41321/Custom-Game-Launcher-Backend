#include "controllers/v1/DeveloperTokenController.h"

#include <json/json.h>

#include <utility>
#include <vector>

#include "app/AppContext.h"
#include "app/HttpError.h"
#include "app/JsonBody.h"
#include "controllers/v1/CatalogJson.h"
#include "services/DeveloperTokenService.h"

namespace launcher::controllers::v1 {
namespace {

const services::DeveloperTokenService& developerTokens() {
    return app::AppContext::instance().developerTokenService();
}

Json::Value tokenToJson(const domain::DeveloperToken& token) {
    Json::Value json;
    json["id"] = token.id;
    json["name"] = token.name;
    json["hint"] = token.hint;
    json["scopes"] = Json::Value(Json::arrayValue);
    for (const auto scope : token.scopes) {
        json["scopes"].append(domain::toString(scope));
    }
    json["allGames"] = token.allGames;
    json["games"] = Json::Value(Json::arrayValue);
    for (const auto& game : token.games) {
        Json::Value entry;
        entry["id"] = game.id;
        entry["title"] = game.title;
        json["games"].append(entry);
    }
    json["createdAt"] = token.createdAt;
    json["expiresAt"] = token.expiresAt;
    if (!token.lastUsedAt.empty()) {
        json["lastUsedAt"] = token.lastUsedAt;
    }
    if (!token.revokedAt.empty()) {
        json["revokedAt"] = token.revokedAt;
    }
    json["status"] = !token.revokedAt.empty() ? "revoked" : token.expired ? "expired" : "active";
    return json;
}

std::vector<std::string> optionalStrings(const Json::Value& body, const char* field) {
    std::vector<std::string> values;
    if (!body.isMember(field) || body[field].isNull()) {
        return values;
    }
    if (!body[field].isArray()) {
        throw common::ApiException(common::ErrorCode::InvalidInput,
                                   std::string(field) + " must be an array of strings");
    }
    for (const auto& value : body[field]) {
        if (!value.isString()) {
            throw common::ApiException(common::ErrorCode::InvalidInput,
                                       std::string(field) + " must be an array of strings");
        }
        values.push_back(value.asString());
    }
    return values;
}

} // namespace

drogon::Task<>
DeveloperTokenController::list(drogon::HttpRequestPtr request,
                               std::function<void(const drogon::HttpResponsePtr&)> callback) {
    auto tokens = co_await developerTokens().list(actorOf(request));
    if (!tokens.ok()) {
        throw common::ApiException(tokens.error());
    }

    Json::Value body;
    body["items"] = Json::Value(Json::arrayValue);
    for (const auto& token : tokens.value()) {
        body["items"].append(tokenToJson(token));
    }
    callback(jsonResponse(request, body));
    co_return;
}

drogon::Task<>
DeveloperTokenController::create(drogon::HttpRequestPtr request,
                                 std::function<void(const drogon::HttpResponsePtr&)> callback) {
    const auto body = app::requireJsonObject(request);

    services::CreateDeveloperTokenCommand command;
    command.name = app::optionalString(body, "name");
    command.scopes = optionalStrings(body, "scopes");
    command.allGames = app::optionalBool(body, "allGames");
    command.gameIds = optionalStrings(body, "gameIds");
    if (body.isMember("expiresInDays")) {
        command.lifetimeDays = app::requireInt64(body, "expiresInDays");
    }

    auto created = co_await developerTokens().create(actorOf(request), std::move(command));
    if (!created.ok()) {
        throw common::ApiException(created.error());
    }

    auto json = tokenToJson(created.value().token);
    json["secret"] = created.value().secret;
    auto response = jsonResponse(request, json, drogon::k201Created);
    // The only answer this server gives that holds a long-lived secret.
    response->addHeader("Cache-Control", "no-store");
    callback(response);
    co_return;
}

drogon::Task<>
DeveloperTokenController::revoke(drogon::HttpRequestPtr request,
                                 std::function<void(const drogon::HttpResponsePtr&)> callback,
                                 std::string tokenId) {
    auto revoked = co_await developerTokens().revoke(actorOf(request), std::move(tokenId));
    if (!revoked.ok()) {
        throw common::ApiException(revoked.error());
    }
    callback(noContentResponse(request));
    co_return;
}

drogon::Task<>
DeveloperTokenController::describe(drogon::HttpRequestPtr request,
                                   std::function<void(const drogon::HttpResponsePtr&)> callback) {
    auto description = co_await developerTokens().describe(actorOf(request));
    if (!description.ok()) {
        throw common::ApiException(description.error());
    }

    auto json = tokenToJson(description.value().token);
    json["account"]["displayName"] = description.value().displayName;
    json["account"]["uploadQuotaBytes"] =
        static_cast<Json::Int64>(description.value().uploadQuotaBytes);
    json["account"]["uploadUsedBytes"] =
        static_cast<Json::Int64>(description.value().uploadUsedBytes);
    callback(jsonResponse(request, json));
    co_return;
}

} // namespace launcher::controllers::v1
