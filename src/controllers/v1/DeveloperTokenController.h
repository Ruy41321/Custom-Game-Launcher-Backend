#pragma once

#include <drogon/HttpController.h>
#include <drogon/utils/coroutine.h>

#include <functional>
#include <string>

namespace launcher::controllers::v1 {

/// The credentials an account gives to its programs, and the route where a program asks what the
/// one it holds may do.
class DeveloperTokenController : public drogon::HttpController<DeveloperTokenController> {
  public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(DeveloperTokenController::list,
                  "/api/v1/me/developer-tokens",
                  drogon::Get,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(DeveloperTokenController::create,
                  "/api/v1/me/developer-tokens",
                  drogon::Post,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(DeveloperTokenController::revoke,
                  "/api/v1/me/developer-tokens/{1}",
                  drogon::Delete,
                  "launcher::filters::JwtAuthFilter");
    ADD_METHOD_TO(DeveloperTokenController::describe,
                  "/api/v1/me/token",
                  drogon::Get,
                  "launcher::filters::JwtAuthFilter");
    METHOD_LIST_END

    drogon::Task<> list(drogon::HttpRequestPtr request,
                        std::function<void(const drogon::HttpResponsePtr&)> callback);

    drogon::Task<> create(drogon::HttpRequestPtr request,
                          std::function<void(const drogon::HttpResponsePtr&)> callback);

    drogon::Task<> revoke(drogon::HttpRequestPtr request,
                          std::function<void(const drogon::HttpResponsePtr&)> callback,
                          std::string tokenId);

    drogon::Task<> describe(drogon::HttpRequestPtr request,
                            std::function<void(const drogon::HttpResponsePtr&)> callback);
};

} // namespace launcher::controllers::v1
