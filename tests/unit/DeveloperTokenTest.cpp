#include <drogon/utils/coroutine.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/Hash.h"
#include "domain/DeveloperToken.h"
#include "domain/Role.h"
#include "domain/ValidationRules.h"
#include "filters/TokenRoutePolicy.h"
#include "services/DeveloperTokenService.h"
#include "support/FakeRepositories.h"

namespace {

using launcher::common::ErrorCode;
using launcher::common::Result;
using launcher::domain::ALL_TOKEN_SCOPES;
using launcher::domain::DeveloperToken;
using launcher::domain::NewAuditEntry;
using launcher::domain::NewDeveloperToken;
using launcher::domain::parseTokenScope;
using launcher::domain::TokenGrant;
using launcher::domain::TokenScope;
using launcher::filters::tokenRouteRefusal;
using launcher::filters::tokenRoutes;
using launcher::repositories::IDeveloperTokenRepository;
using launcher::repositories::TokenHolder;
using launcher::services::CreateDeveloperTokenCommand;
using launcher::services::DeveloperTokenService;
using launcher::testing::FakeUserRepository;

constexpr const char* GAME_ID = "11111111-1111-4111-8111-111111111111";

class FakeDeveloperTokenRepository : public IDeveloperTokenRepository {
  public:
    mutable std::optional<NewDeveloperToken> created;
    mutable std::optional<NewAuditEntry> audit;
    std::optional<TokenHolder> holder;

    drogon::Task<Result<DeveloperToken>> create(NewDeveloperToken token,
                                                NewAuditEntry entry) const override {
        created = token;
        audit = std::move(entry);
        DeveloperToken stored;
        stored.name = token.name;
        co_return Result<DeveloperToken>::success(std::move(stored));
    }

    drogon::Task<std::vector<DeveloperToken>> listForUser(std::string) const override {
        co_return std::vector<DeveloperToken>{};
    }

    drogon::Task<std::optional<DeveloperToken>> find(std::string, std::string) const override {
        co_return std::nullopt;
    }

    drogon::Task<bool> revoke(std::string, std::string, NewAuditEntry) const override {
        co_return false;
    }

    drogon::Task<std::optional<TokenHolder>> authenticate(std::string) const override {
        co_return holder;
    }

    drogon::Task<std::size_t> deleteFinished(int) const override { co_return 0; }
};

class DeveloperTokenServiceTest : public ::testing::Test {
  protected:
    static launcher::domain::Actor developer() {
        launcher::domain::Actor actor;
        actor.userId = "22222222-2222-4222-8222-222222222222";
        actor.permissions = {launcher::domain::permissions::GAME_PUBLISH};
        return actor;
    }

    static CreateDeveloperTokenCommand command() {
        CreateDeveloperTokenCommand request;
        request.name = "  build script  ";
        request.scopes = {"read", "builds.upload", "read"};
        request.gameIds = {GAME_ID};
        return request;
    }

    static TokenHolder workingHolder() {
        TokenHolder holder;
        holder.grant.scopes = {TokenScope::Read};
        holder.userId = "22222222-2222-4222-8222-222222222222";
        holder.permissions = {launcher::domain::permissions::GAME_PUBLISH, "admin.users.manage"};
        holder.isActive = true;
        return holder;
    }

    FakeDeveloperTokenRepository tokens;
    FakeUserRepository users;
    DeveloperTokenService service{tokens, users};
};

TEST_F(DeveloperTokenServiceTest, StoresTheHashAndGivesTheSecretOnce) {
    const auto result = drogon::sync_wait(service.create(developer(), command()));

    ASSERT_TRUE(result.ok());
    const auto& secret = result.value().secret;
    EXPECT_TRUE(launcher::domain::looksLikeDeveloperToken(secret));
    EXPECT_GT(secret.size(), 40U);
    EXPECT_EQ(tokens.created->tokenHash, launcher::common::sha256Hex(secret));
    EXPECT_EQ(tokens.created->hint, secret.substr(0, 10));
    EXPECT_EQ(tokens.created->name, "build script");
    EXPECT_EQ(tokens.created->scopes.size(), 2U) << "a repeated scope counts once";
    for (const auto& [key, value] : tokens.audit->metadata) {
        EXPECT_EQ(value.find(secret), std::string::npos) << key;
        EXPECT_EQ(value.find(tokens.created->tokenHash), std::string::npos) << key;
    }
}

TEST_F(DeveloperTokenServiceTest, NeedsAGameUnlessItMayMakeItsOwn) {
    auto request = command();
    request.gameIds.clear();
    EXPECT_FALSE(drogon::sync_wait(service.create(developer(), request)).ok());

    request.scopes.push_back("games.create");
    EXPECT_TRUE(drogon::sync_wait(service.create(developer(), request)).ok());

    request.allGames = true;
    request.gameIds = {GAME_ID};
    EXPECT_FALSE(drogon::sync_wait(service.create(developer(), request)).ok())
        << "all of them and only one is not an answer";
}

TEST_F(DeveloperTokenServiceTest, ATokenCannotManageTokens) {
    auto actor = developer();
    actor.token = TokenGrant{};
    actor.token->scopes.assign(std::begin(ALL_TOKEN_SCOPES), std::end(ALL_TOKEN_SCOPES));
    actor.token->allGames = true;

    EXPECT_EQ(drogon::sync_wait(service.create(actor, command())).error().code,
              ErrorCode::Forbidden);
    EXPECT_EQ(drogon::sync_wait(service.list(actor)).error().code, ErrorCode::Forbidden);
    EXPECT_EQ(drogon::sync_wait(service.revoke(actor, GAME_ID)).error().code, ErrorCode::Forbidden);
    EXPECT_FALSE(tokens.created.has_value());
}

TEST_F(DeveloperTokenServiceTest, LeavesTheOperatorsPermissionsBehind) {
    tokens.holder = workingHolder();

    const auto claims = drogon::sync_wait(service.authenticate("gldev_x"));

    ASSERT_TRUE(claims.ok());
    EXPECT_EQ(claims.value().permissions,
              std::vector<std::string>{launcher::domain::permissions::GAME_PUBLISH});
    EXPECT_TRUE(claims.value().developerToken.has_value());
}

TEST_F(DeveloperTokenServiceTest, RefusesATokenThatNoLongerCounts) {
    const auto works = [&](const auto& change) {
        tokens.holder = workingHolder();
        change(*tokens.holder);
        return drogon::sync_wait(service.authenticate("gldev_x")).ok();
    };

    EXPECT_TRUE(works([](TokenHolder&) {}));
    EXPECT_FALSE(works([](TokenHolder& holder) { holder.isRevoked = true; }));
    EXPECT_FALSE(works([](TokenHolder& holder) { holder.isExpired = true; }));
    EXPECT_FALSE(works([](TokenHolder& holder) { holder.isActive = false; }));
    EXPECT_FALSE(works([](TokenHolder& holder) { holder.passwordChangeRequired = true; }));
    EXPECT_FALSE(works([](TokenHolder& holder) { holder.permissions = {"admin.users.manage"}; }));

    tokens.holder.reset();
    EXPECT_FALSE(drogon::sync_wait(service.authenticate("gldev_x")).ok());
}

TEST(TokenScopeTest, EveryNameReadsBackAsItself) {
    for (const auto scope : ALL_TOKEN_SCOPES) {
        EXPECT_EQ(parseTokenScope(launcher::domain::toString(scope)), scope);
    }
    EXPECT_FALSE(parseTokenScope("").has_value());
    EXPECT_FALSE(parseTokenScope("admin").has_value());
}

TEST(TokenRoutePolicyTest, RefusesARouteNobodyListed) {
    TokenGrant everything;
    everything.scopes.assign(std::begin(ALL_TOKEN_SCOPES), std::end(ALL_TOKEN_SCOPES));
    everything.allGames = true;

    for (const auto* pattern : {"/api/v1/me/password",
                                "/api/v1/me/developer-tokens",
                                "/api/v1/me/library",
                                "/admin/api/users",
                                "/api/v1/something-new"}) {
        const auto refusal = tokenRouteRefusal(drogon::Post, pattern, everything);
        ASSERT_TRUE(refusal.has_value()) << pattern;
        EXPECT_EQ(refusal->code, ErrorCode::Forbidden);
        EXPECT_EQ(refusal->rule, launcher::domain::rules::TOKEN_NOT_ACCEPTED);
    }
}

TEST(TokenRoutePolicyTest, TheMethodCountsAsMuchAsThePath) {
    TokenGrant reader;
    reader.scopes = {TokenScope::Read};
    reader.allGames = true;

    EXPECT_FALSE(tokenRouteRefusal(drogon::Get, "/api/v1/games/{1}", reader).has_value());
    EXPECT_TRUE(tokenRouteRefusal(drogon::Patch, "/api/v1/games/{1}", reader).has_value());
    EXPECT_TRUE(tokenRouteRefusal(drogon::Delete, "/api/v1/games/{1}", reader).has_value());
}

TEST(TokenRoutePolicyTest, NoRouteIsOpenToATokenWithoutScopesButItsOwnDescription) {
    for (const auto& route : tokenRoutes()) {
        const auto refused =
            tokenRouteRefusal(route.method, route.pattern, TokenGrant{}).has_value();
        EXPECT_EQ(refused, route.pattern != "/api/v1/me/token") << route.pattern;
    }
}

} // namespace
