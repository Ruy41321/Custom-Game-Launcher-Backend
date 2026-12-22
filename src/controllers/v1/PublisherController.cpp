#include "controllers/v1/PublisherController.h"

#include <json/json.h>

#include <utility>

#include "app/AppContext.h"
#include "app/HttpError.h"
#include "app/JsonBody.h"
#include "controllers/v1/CatalogJson.h"
#include "services/PublisherService.h"

namespace launcher::controllers::v1 {
namespace {

const services::PublisherService& publishers() {
    return app::AppContext::instance().publisherService();
}

} // namespace

drogon::Task<>
PublisherController::list(drogon::HttpRequestPtr request,
                          std::function<void(const drogon::HttpResponsePtr&)> callback) {
    // Paging is read by the same parser every other list uses.
    const auto paging = gameQueryOf(request);
    repositories::PublisherQuery query;
    query.search = paging.search;
    query.limit = paging.limit;
    query.offset = paging.offset;

    auto page = co_await publishers().list(actorOf(request), query);
    if (!page.ok()) {
        throw common::ApiException(page.error());
    }

    Json::Value items(Json::arrayValue);
    for (const auto& profile : page.value().items) {
        items.append(publisherToJson(profile));
    }
    Json::Value body;
    body["items"] = items;
    body["total"] = static_cast<Json::Int64>(page.value().total);
    body["limit"] = query.limit;
    body["offset"] = query.offset;
    callback(jsonResponse(request, body));
    co_return;
}

drogon::Task<>
PublisherController::detail(drogon::HttpRequestPtr request,
                            std::function<void(const drogon::HttpResponsePtr&)> callback,
                            std::string userId) {
    auto profile = co_await publishers().find(actorOf(request), std::move(userId));
    if (!profile.ok()) {
        throw common::ApiException(profile.error());
    }
    callback(jsonResponse(request, publisherToJson(profile.value())));
    co_return;
}

drogon::Task<>
PublisherController::products(drogon::HttpRequestPtr request,
                              std::function<void(const drogon::HttpResponsePtr&)> callback,
                              std::string userId) {
    const auto query = gameQueryOf(request);
    auto page = co_await publishers().products(actorOf(request), std::move(userId), query);
    if (!page.ok()) {
        throw common::ApiException(page.error());
    }
    callback(jsonResponse(request, gamePageToJson(page.value(), query.limit, query.offset)));
    co_return;
}

drogon::Task<>
PublisherController::ownProfile(drogon::HttpRequestPtr request,
                                std::function<void(const drogon::HttpResponsePtr&)> callback) {
    auto profile = co_await publishers().own(actorOf(request));
    if (!profile.ok()) {
        throw common::ApiException(profile.error());
    }
    callback(jsonResponse(request, publisherToJson(profile.value())));
    co_return;
}

drogon::Task<>
PublisherController::updateProfile(drogon::HttpRequestPtr request,
                                   std::function<void(const drogon::HttpResponsePtr&)> callback) {
    const auto body = app::requireJsonObject(request);

    // Absent means "leave alone", as on every PATCH here.
    auto profile =
        body.isMember("bio")
            ? co_await publishers().setBio(actorOf(request), app::optionalString(body, "bio"))
            : co_await publishers().own(actorOf(request));
    if (!profile.ok()) {
        throw common::ApiException(profile.error());
    }
    callback(jsonResponse(request, publisherToJson(profile.value())));
    co_return;
}

drogon::Task<>
PublisherController::uploadAvatar(drogon::HttpRequestPtr request,
                                  std::function<void(const drogon::HttpResponsePtr&)> callback) {
    const auto body = request->getBody();
    std::string bytes(body.data(), body.size());

    auto profile = co_await publishers().setAvatar(actorOf(request), std::move(bytes));
    if (!profile.ok()) {
        throw common::ApiException(profile.error());
    }
    callback(jsonResponse(request, publisherToJson(profile.value())));
    co_return;
}

drogon::Task<>
PublisherController::removeAvatar(drogon::HttpRequestPtr request,
                                  std::function<void(const drogon::HttpResponsePtr&)> callback) {
    auto removed = co_await publishers().removeAvatar(actorOf(request));
    if (!removed.ok()) {
        throw common::ApiException(removed.error());
    }
    callback(noContentResponse(request));
    co_return;
}

} // namespace launcher::controllers::v1
