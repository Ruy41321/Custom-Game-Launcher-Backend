#include "filters/JwtAuthFilter.h"

#include <spdlog/spdlog.h>

#include <trantor/net/EventLoop.h>

#include <string>
#include <utility>

#include "app/AppContext.h"
#include "app/HttpError.h"
#include "common/Error.h"
#include "common/Logging.h"
#include "domain/DeveloperToken.h"
#include "filters/TokenRoutePolicy.h"
#include "services/DeveloperTokenService.h"

namespace launcher::filters {
namespace {

using common::Error;
using common::ErrorCode;

constexpr std::string_view BEARER_PREFIX = "Bearer ";

std::string extractBearerToken(const drogon::HttpRequestPtr& request) {
    const std::string& header = request->getHeader("Authorization");
    if (header.size() <= BEARER_PREFIX.size() ||
        header.compare(0, BEARER_PREFIX.size(), BEARER_PREFIX) != 0) {
        return {};
    }
    return header.substr(BEARER_PREFIX.size());
}

/// The per-account ceiling lives here rather than on each route's filter list, and that is
/// the whole point: every authenticated route on this server runs through this filter, so
/// there is no route present or future that can be given a token-holding caller with no
/// limit at all by somebody forgetting a line. It runs after verification because the key
/// is the account, and an unverified token names nobody. A developer token spends its account's
/// allowance: ten tokens are not ten accounts.
drogon::HttpResponsePtr rateLimitRefusal(const drogon::HttpRequestPtr& request,
                                         const std::string& userId) {
    auto& limiter = app::AppContext::instance().accountRateLimiter();
    if (limiter.tryAcquire(userId)) {
        return nullptr;
    }

    const auto retryAfter = limiter.retryAfter(userId);
    spdlog::warn("rate limited account={} path={}",
                 common::escapeJson(userId),
                 common::escapeJson(request->path()));

    auto response = app::makeErrorResponse(
        Error{ErrorCode::RateLimited, "too many requests on this account; please slow down"},
        app::requestIdOf(request));
    response->addHeader("Retry-After", std::to_string(retryAfter.count()));
    return response;
}

/// Checks a developer token and answers what to refuse the request with, or null to let it by.
drogon::Task<drogon::HttpResponsePtr> admitDeveloperToken(drogon::HttpRequestPtr request,
                                                          std::string secret) {
    auto claims = co_await app::AppContext::instance().developerTokenService().authenticate(secret);
    if (!claims.ok()) {
        co_return app::makeErrorResponse(claims.error(), app::requestIdOf(request));
    }
    if (auto limited = rateLimitRefusal(request, claims.value().userId)) {
        co_return limited;
    }
    if (const auto refusal = tokenRouteRefusal(
            request->method(), request->matchedPathPattern(), *claims.value().developerToken)) {
        co_return app::makeErrorResponse(*refusal, app::requestIdOf(request));
    }
    request->attributes()->insert(AUTH_CLAIMS_ATTRIBUTE, std::move(claims).value());
    co_return nullptr;
}

/// The database answers on its own thread, and the rest of the request belongs on the one it
/// arrived on.
drogon::AsyncTask filterDeveloperToken(drogon::HttpRequestPtr request,
                                       std::string secret,
                                       drogon::FilterCallback reject,
                                       drogon::FilterChainCallback proceed) {
    auto* const loop = trantor::EventLoop::getEventLoopOfCurrentThread();

    drogon::HttpResponsePtr refusal;
    try {
        refusal = co_await admitDeveloperToken(request, std::move(secret));
    } catch (const std::exception& e) {
        spdlog::error("developer token check failed: {}", common::escapeJson(e.what()));
        refusal = app::makeErrorResponse(
            Error{ErrorCode::Internal, "the developer token could not be checked"},
            app::requestIdOf(request));
    }

    auto resume =
        [refusal = std::move(refusal), reject = std::move(reject), proceed = std::move(proceed)]() {
            if (refusal) {
                reject(refusal);
            } else {
                proceed();
            }
        };
    if (loop != nullptr) {
        loop->queueInLoop(std::move(resume));
    } else {
        resume();
    }
}

} // namespace

void JwtAuthFilter::doFilter(const drogon::HttpRequestPtr& request,
                             drogon::FilterCallback&& reject,
                             drogon::FilterChainCallback&& proceed) {
    const auto requestId = app::requestIdOf(request);
    const auto token = extractBearerToken(request);

    if (token.empty()) {
        reject(app::makeErrorResponse(
            Error{ErrorCode::Unauthenticated, "a bearer access token is required"}, requestId));
        return;
    }

    if (domain::looksLikeDeveloperToken(token)) {
        filterDeveloperToken(request, token, std::move(reject), std::move(proceed));
        return;
    }

    auto claims = app::AppContext::instance().tokenService().verifyAccessToken(token);
    if (!claims.ok()) {
        reject(app::makeErrorResponse(claims.error(), requestId));
        return;
    }

    if (const auto limited = rateLimitRefusal(request, claims.value().userId)) {
        reject(limited);
        return;
    }

    // An account holding a password an operator chose for it reaches exactly one route. The
    // check is here, after verification, for the reason the limiter above is: every
    // authenticated route on this server runs through this filter, so no route can be added
    // later that a flagged session reaches because somebody forgot a line. It costs no
    // database read — the flag rides in the token, and is therefore as stale as the token,
    // which is what changing the password re-issues.
    if (claims.value().passwordChangeRequired && request->path() != PASSWORD_CHANGE_PATH) {
        reject(app::makeErrorResponse(
            Error{ErrorCode::PasswordChangeRequired,
                  "this account is using a temporary password and must choose a new one"},
            requestId));
        return;
    }

    request->attributes()->insert(AUTH_CLAIMS_ATTRIBUTE, std::move(claims).value());
    proceed();
}

std::optional<services::AccessTokenClaims>
authenticatedClaims(const drogon::HttpRequestPtr& request) {
    const auto& attributes = request->attributes();
    if (!attributes->find(AUTH_CLAIMS_ATTRIBUTE)) {
        return std::nullopt;
    }
    return attributes->get<services::AccessTokenClaims>(AUTH_CLAIMS_ATTRIBUTE);
}

const services::AccessTokenClaims& requireClaims(const drogon::HttpRequestPtr& request) {
    const auto& attributes = request->attributes();
    if (!attributes->find(AUTH_CLAIMS_ATTRIBUTE)) {
        throw common::ApiException(ErrorCode::Internal,
                                   "this route is missing its authentication filter");
    }
    return attributes->get<services::AccessTokenClaims>(AUTH_CLAIMS_ATTRIBUTE);
}

void requirePermission(const drogon::HttpRequestPtr& request, std::string_view permission) {
    if (!requireClaims(request).hasPermission(permission)) {
        throw common::ApiException(ErrorCode::Forbidden, "you do not have permission to do that");
    }
}

} // namespace launcher::filters
