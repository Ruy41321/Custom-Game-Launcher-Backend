#pragma once

#include <drogon/HttpController.h>
#include <drogon/utils/coroutine.h>

#include <functional>
#include <string>

namespace launcher::controllers::v1 {

/// The people who publish here, and an account's own public profile.
///
/// The picture is the raw request body, like every other image: see MediaController.
class PublisherController : public drogon::HttpController<PublisherController> {
  public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(PublisherController::list,
                  "/api/v1/publishers",
                  drogon::Get,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(PublisherController::detail,
                  "/api/v1/publishers/{1}",
                  drogon::Get,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(PublisherController::products,
                  "/api/v1/publishers/{1}/products",
                  drogon::Get,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(PublisherController::ownProfile,
                  "/api/v1/me/profile",
                  drogon::Get,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(PublisherController::updateProfile,
                  "/api/v1/me/profile",
                  drogon::Patch,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(PublisherController::uploadAvatar,
                  "/api/v1/me/avatar",
                  drogon::Post,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(PublisherController::removeAvatar,
                  "/api/v1/me/avatar",
                  drogon::Delete,
                  "launcher::filters::JwtAuthFilter");
    METHOD_LIST_END

    drogon::Task<> list(drogon::HttpRequestPtr request,
                        std::function<void(const drogon::HttpResponsePtr&)> callback);

    drogon::Task<> detail(drogon::HttpRequestPtr request,
                          std::function<void(const drogon::HttpResponsePtr&)> callback,
                          std::string userId);

    drogon::Task<> products(drogon::HttpRequestPtr request,
                            std::function<void(const drogon::HttpResponsePtr&)> callback,
                            std::string userId);

    drogon::Task<> ownProfile(drogon::HttpRequestPtr request,
                              std::function<void(const drogon::HttpResponsePtr&)> callback);

    drogon::Task<> updateProfile(drogon::HttpRequestPtr request,
                                 std::function<void(const drogon::HttpResponsePtr&)> callback);

    drogon::Task<> uploadAvatar(drogon::HttpRequestPtr request,
                                std::function<void(const drogon::HttpResponsePtr&)> callback);

    drogon::Task<> removeAvatar(drogon::HttpRequestPtr request,
                                std::function<void(const drogon::HttpResponsePtr&)> callback);
};

} // namespace launcher::controllers::v1
