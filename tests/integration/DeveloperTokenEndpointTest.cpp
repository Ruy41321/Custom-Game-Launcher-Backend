#include <gtest/gtest.h>

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpResponse.h>
#include <json/json.h>

#include <atomic>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "common/Hash.h"
#include "filters/TokenRoutePolicy.h"
#include "integration/AppHarness.h"

namespace {

using launcher::common::sha256Hex;
using launcher::testing::AppHarness;

const std::string TOKENS = "/api/v1/me/developer-tokens";

AppHarness& harness() {
    return *AppHarness::current();
}

std::string uniqueName(const std::string& prefix) {
    static std::atomic<int> counter{0};
    return prefix + std::to_string(counter.fetch_add(1));
}

Json::Value bodyOf(const drogon::HttpResponsePtr& response) {
    const auto json = response->getJsonObject();
    EXPECT_NE(json, nullptr) << "expected a JSON body, got: " << response->body();
    return json == nullptr ? Json::Value{} : *json;
}

Json::Value arrayOf(const std::vector<std::string>& values) {
    Json::Value array(Json::arrayValue);
    for (const auto& value : values) {
        array.append(value);
    }
    return array;
}

const std::vector<std::string> EVERY_SCOPE{"read",
                                           "profile",
                                           "games.create",
                                           "games.edit",
                                           "games.visibility",
                                           "media",
                                           "devlog",
                                           "builds.upload",
                                           "versions.publish",
                                           "delete"};

std::vector<std::string> everyScopeBut(const std::string& missing) {
    auto scopes = EVERY_SCOPE;
    std::erase(scopes, missing);
    return scopes;
}

/// An account that publishes, and the games and tokens made with it.
struct Developer {
    std::string email;
    std::string session;
    std::string userId;

    std::string game(const std::string& visibility = "draft") const {
        Json::Value body;
        body["title"] = uniqueName("Token Game ");
        body["visibility"] = visibility;
        const auto created = harness().postJson("/api/v1/games", body, session);
        EXPECT_EQ(created->statusCode(), drogon::k201Created) << created->body();
        return bodyOf(created)["id"].asString();
    }

    std::string version(const std::string& gameId, bool publish = false) const {
        Json::Value body;
        body["semver"] = "1.0." + uniqueName("");
        body["publish"] = publish;
        const auto created =
            harness().postJson("/api/v1/games/" + gameId + "/versions", body, session);
        EXPECT_EQ(created->statusCode(), drogon::k201Created) << created->body();
        return bodyOf(created)["id"].asString();
    }

    /// The creation response, secret included. No game means all of them.
    Json::Value createToken(const std::vector<std::string>& scopes,
                            const std::vector<std::string>& games = {},
                            bool allGames = true) const {
        Json::Value body;
        body["name"] = uniqueName("tool ");
        body["scopes"] = arrayOf(scopes);
        body["allGames"] = games.empty() && allGames;
        body["gameIds"] = arrayOf(games);
        const auto created = harness().postJson(TOKENS, body, session);
        EXPECT_EQ(created->statusCode(), drogon::k201Created) << created->body();
        return bodyOf(created);
    }

    std::string token(const std::vector<std::string>& scopes,
                      const std::vector<std::string>& games = {}) const {
        return createToken(scopes, games)["secret"].asString();
    }
};

Developer newDeveloper() {
    harness().resetRateLimiter();
    Developer developer;
    developer.email = uniqueName("tokens") + "@developer.test";
    const auto session = harness().createSessionWithRole(developer.email, "dev");
    developer.session = session["accessToken"].asString();
    developer.userId = session["user"]["id"].asString();
    return developer;
}

void expectMissingScope(const drogon::HttpResponsePtr& response, const std::string& scope) {
    ASSERT_EQ(response->statusCode(), drogon::k403Forbidden) << response->body();
    const auto body = bodyOf(response);
    EXPECT_EQ(body["rule"].asString(), "token_scope_missing");
    EXPECT_EQ(body["ruleArgs"][0].asString(), scope);
}

drogon::HttpResponsePtr createBuild(const std::string& gameId,
                                    const std::string& versionId,
                                    const std::string& token,
                                    bool replace = false) {
    Json::Value body;
    body["platform"] = "windows";
    if (replace) {
        body["replace"] = true;
    }
    return harness().postJson(
        "/api/v1/games/" + gameId + "/versions/" + versionId + "/builds", body, token);
}

/// Uploads one file and finishes the build. Returns the answer to the manifest.
drogon::HttpResponsePtr
finishBuild(const std::string& buildId, const std::string& content, const std::string& token) {
    Json::Value declared;
    declared["sha256"] = sha256Hex(content);
    declared["size"] = static_cast<Json::Int64>(content.size());
    const auto started =
        harness().postJson("/api/v1/builds/" + buildId + "/uploads", declared, token);
    EXPECT_EQ(started->statusCode(), drogon::k201Created) << started->body();
    const auto sent = harness().patchBinary(
        "/api/v1/uploads/" + bodyOf(started)["id"].asString(), content, 0, token);
    EXPECT_EQ(sent->statusCode(), drogon::k200OK) << sent->body();

    Json::Value file;
    file["path"] = "game.exe";
    file["sha256"] = sha256Hex(content);
    Json::Value manifest;
    manifest["files"].append(file);
    manifest["entrypoint"] = "game.exe";
    return harness().postJson("/api/v1/builds/" + buildId + "/manifest", manifest, token);
}

std::string readyBuild(const std::string& gameId,
                       const std::string& versionId,
                       const std::string& content,
                       const std::string& token) {
    const auto created = createBuild(gameId, versionId, token);
    EXPECT_EQ(created->statusCode(), drogon::k201Created) << created->body();
    const auto id = bodyOf(created)["id"].asString();
    const auto finished = finishBuild(id, content, token);
    EXPECT_EQ(finished->statusCode(), drogon::k200OK) << finished->body();
    return id;
}

std::string scalar(const std::string& sql) {
    return harness().database().scalar(sql);
}

// ---------------------------------------------------------------------------
// Making, listing and revoking
// ---------------------------------------------------------------------------

TEST(DeveloperTokenEndpointTest, ShowsTheSecretOnceAndStoresOnlyItsHash) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto gameId = developer.game();

    const auto created = developer.createToken({"read", "builds.upload"}, {gameId});
    const auto secret = created["secret"].asString();
    EXPECT_EQ(secret.rfind("gldev_", 0), 0U);
    EXPECT_EQ(created["games"][0]["id"].asString(), gameId);
    EXPECT_FALSE(created["expiresAt"].asString().empty());

    const auto listed = harness().get(TOKENS, developer.session);
    ASSERT_EQ(listed->statusCode(), drogon::k200OK) << listed->body();
    EXPECT_EQ(std::string(listed->body()).find(secret), std::string::npos);
    const auto item = bodyOf(listed)["items"][0];
    EXPECT_FALSE(item.isMember("secret"));
    EXPECT_FALSE(item.isMember("lastUsedAt"));
    EXPECT_EQ(item["status"].asString(), "active");
    EXPECT_EQ(secret.rfind(item["hint"].asString(), 0), 0U);

    EXPECT_EQ(scalar("SELECT token_hash FROM developer_tokens WHERE id = '" +
                     created["id"].asString() + "'"),
              sha256Hex(secret));

    ASSERT_EQ(harness().get("/api/v1/me/games", secret)->statusCode(), drogon::k200OK);
    EXPECT_TRUE(
        bodyOf(harness().get(TOKENS, developer.session))["items"][0].isMember("lastUsedAt"));
}

TEST(DeveloperTokenEndpointTest, RefusesATokenThatMakesNoSense) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto stranger = newDeveloper();
    const auto theirs = stranger.game();

    const auto statusFor = [&](const char* field, const Json::Value& value) {
        Json::Value body;
        body["name"] = "tool";
        body["scopes"] = arrayOf({"read"});
        body["allGames"] = true;
        body[field] = value;
        if (std::string(field) == "gameIds") {
            body["allGames"] = false;
        }
        return harness().postJson(TOKENS, body, developer.session)->statusCode();
    };

    EXPECT_EQ(statusFor("name", "tool"), drogon::k201Created);
    EXPECT_EQ(statusFor("name", "   "), drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("name", std::string(101, 'x')), drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("scopes", arrayOf({})), drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("scopes", arrayOf({"admin.users.manage"})),
              drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("expiresInDays", 0), drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("expiresInDays", 367), drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("gameIds", arrayOf({})), drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("gameIds", arrayOf({"not-an-id"})), drogon::k422UnprocessableEntity);
    EXPECT_EQ(statusFor("gameIds", arrayOf({theirs})), drogon::k404NotFound);
}

TEST(DeveloperTokenEndpointTest, AnAccountThatCannotPublishCannotMakeOne) {
    LAUNCHER_REQUIRE_DATABASE();
    harness().resetRateLimiter();
    const auto session = harness().createVerifiedSession(uniqueName("player") + "@developer.test");

    Json::Value body;
    body["name"] = "tool";
    body["scopes"] = arrayOf({"read"});
    body["allGames"] = true;
    EXPECT_EQ(harness().postJson(TOKENS, body, session["accessToken"].asString())->statusCode(),
              drogon::k403Forbidden);
}

TEST(DeveloperTokenEndpointTest, ARevokedTokenStopsAtOnceAndStaysInTheList) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto stranger = newDeveloper();
    const auto created = developer.createToken({"read"});
    const auto secret = created["secret"].asString();
    const auto path = TOKENS + "/" + created["id"].asString();

    EXPECT_EQ(harness().remove(path, stranger.session)->statusCode(), drogon::k404NotFound);
    ASSERT_EQ(harness().get("/api/v1/me/games", secret)->statusCode(), drogon::k200OK);

    ASSERT_EQ(harness().remove(path, developer.session)->statusCode(), drogon::k204NoContent);
    EXPECT_EQ(harness().get("/api/v1/me/games", secret)->statusCode(), drogon::k401Unauthorized);
    EXPECT_EQ(harness().remove(path, developer.session)->statusCode(), drogon::k204NoContent);
    EXPECT_EQ(bodyOf(harness().get(TOKENS, developer.session))["items"][0]["status"].asString(),
              "revoked");

    EXPECT_EQ(scalar("SELECT string_agg(action, ',' ORDER BY id) FROM audit_log "
                     "WHERE entity_type = 'developer_token' AND entity_id = '" +
                     created["id"].asString() + "'"),
              "developer_token.created,developer_token.revoked");
}

TEST(DeveloperTokenEndpointTest, AnExpiredOrInventedTokenIsNobody) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto created = developer.createToken({"read"});
    harness().database().exec("UPDATE developer_tokens SET expires_at = now() - interval '1 s' "
                              "WHERE id = '" +
                              created["id"].asString() + "'");

    EXPECT_EQ(harness().get("/api/v1/me/games", created["secret"].asString())->statusCode(),
              drogon::k401Unauthorized);
    EXPECT_EQ(harness().get("/api/v1/me/games", "gldev_invented")->statusCode(),
              drogon::k401Unauthorized);
    EXPECT_EQ(harness().get("/api/v1/me/games", "gldev_")->statusCode(), drogon::k401Unauthorized);
}

TEST(DeveloperTokenEndpointTest, ATokenStopsWithItsAccount) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto works = [](const std::string& secret) {
        return harness().get("/api/v1/me/games", secret)->statusCode() == drogon::k200OK;
    };

    const auto demoted = newDeveloper();
    const auto demotedToken = demoted.token({"read"});
    ASSERT_TRUE(works(demotedToken));
    harness().database().exec("DELETE FROM user_roles WHERE user_id = '" + demoted.userId +
                              "' AND role_id = (SELECT id FROM roles WHERE key = 'dev')");
    EXPECT_FALSE(works(demotedToken));

    const auto disabled = newDeveloper();
    const auto disabledToken = disabled.token({"read"});
    harness().database().exec("UPDATE users SET is_active = false WHERE id = '" + disabled.userId +
                              "'");
    EXPECT_FALSE(works(disabledToken));

    const auto changed = newDeveloper();
    const auto changedToken = changed.token({"read"});
    Json::Value reset;
    reset["email"] = changed.email;
    ASSERT_EQ(harness().postJson("/api/v1/auth/password-reset/request", reset)->statusCode(),
              drogon::k200OK);
    Json::Value confirm;
    confirm["token"] = harness().tokenMailedTo(changed.email);
    confirm["password"] = "a different long password";
    confirm["newPassword"] = "a different long password";
    const auto confirmed = harness().postJson("/api/v1/auth/password-reset/confirm", confirm);
    ASSERT_LT(static_cast<int>(confirmed->statusCode()), 300) << confirmed->body();
    EXPECT_FALSE(works(changedToken));
}

TEST(DeveloperTokenEndpointTest, AnAccountHasALimitedNumberOfWorkingTokens) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    std::string last;
    for (int i = 0; i < launcher::domain::MAX_ACTIVE_TOKENS_PER_USER; ++i) {
        last = developer.createToken({"read"})["id"].asString();
    }

    Json::Value body;
    body["name"] = "one too many";
    body["scopes"] = arrayOf({"read"});
    body["allGames"] = true;
    EXPECT_EQ(harness().postJson(TOKENS, body, developer.session)->statusCode(),
              drogon::k409Conflict);
    ASSERT_EQ(harness().remove(TOKENS + "/" + last, developer.session)->statusCode(),
              drogon::k204NoContent);
    EXPECT_EQ(harness().postJson(TOKENS, body, developer.session)->statusCode(),
              drogon::k201Created);
}

// ---------------------------------------------------------------------------
// Where a token may go
// ---------------------------------------------------------------------------

/// Reads the routes from the running server, so a route added tomorrow is in this test tomorrow.
TEST(DeveloperTokenEndpointTest, EveryRouteRefusesATokenUnlessItIsListed) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto secret = developer.token(EVERY_SCOPE);

    std::set<std::pair<std::string, drogon::HttpMethod>> listed;
    for (const auto& route : launcher::filters::tokenRoutes()) {
        listed.emplace(std::string(route.pattern), route.method);
    }

    std::size_t found = 0;
    std::size_t refused = 0;
    const std::string anyId = "00000000-0000-0000-0000-000000000000";
    for (const auto& [pattern, method, description] : drogon::app().getHandlersInfo()) {
        if (listed.contains({pattern, method})) {
            ++found;
            continue;
        }
        // The administrative surface answers on its own port, where the test below looks.
        if (pattern.rfind("/api/v1/", 0) != 0 || pattern.find("/admin/") != std::string::npos) {
            continue;
        }

        std::string path = pattern;
        for (const std::string placeholder : {"{1}", "{2}"}) {
            if (const auto at = path.find(placeholder); at != std::string::npos) {
                path.replace(at, placeholder.size(), anyId);
            }
        }
        // What needs no credential ignores one, so only the authenticated routes have to refuse.
        const auto anonymous = [&] {
            switch (method) {
            case drogon::Get:
                return harness().get(path);
            case drogon::Put:
                return harness().put(path);
            case drogon::Delete:
                return harness().remove(path);
            case drogon::Patch:
                return harness().patchJson(path, Json::Value(Json::objectValue));
            default:
                return harness().postJson(path, Json::Value(Json::objectValue));
            }
        }();
        harness().resetRateLimiter();
        if (anonymous->statusCode() != drogon::k401Unauthorized ||
            pattern.rfind("/api/v1/auth/", 0) == 0) {
            if (pattern != "/api/v1/auth/me") {
                continue;
            }
        }

        const auto response = [&] {
            switch (method) {
            case drogon::Get:
                return harness().get(path, secret);
            case drogon::Put:
                return harness().put(path, secret);
            case drogon::Delete:
                return harness().remove(path, secret);
            case drogon::Patch:
                return harness().patchJson(path, Json::Value(Json::objectValue), secret);
            default:
                return harness().postJson(path, Json::Value(Json::objectValue), secret);
            }
        }();
        harness().resetRateLimiter();
        EXPECT_EQ(response->statusCode(), drogon::k403Forbidden) << pattern << response->body();
        EXPECT_EQ(bodyOf(response)["rule"].asString(), "token_not_accepted") << pattern;
        ++refused;
    }

    // A listed route that matches nothing is a typo that quietly closes it.
    EXPECT_EQ(found, listed.size());
    // Explore, library, download, publishers, featured, password, deletion, token management.
    EXPECT_GE(refused, 15U);
}

TEST(DeveloperTokenEndpointTest, AnOperatorsTokenIsNotAnOperator) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto stranger = newDeveloper();
    const auto theirs = stranger.game();

    harness().resetRateLimiter();
    const auto email = uniqueName("operator") + "@developer.test";
    const auto session = harness().createSessionWithRole(email, "admin");
    harness().database().exec("INSERT INTO user_roles (user_id, role_id) SELECT '" +
                              session["user"]["id"].asString() +
                              "'::uuid, id FROM roles WHERE key = 'dev' ON CONFLICT DO NOTHING");
    Developer operatorAccount;
    operatorAccount.session = bodyOf([&] {
                                  Json::Value refresh;
                                  refresh["refreshToken"] = session["refreshToken"].asString();
                                  return harness().postJson("/api/v1/auth/refresh", refresh);
                              }())["accessToken"]
                                  .asString();
    const auto secret = operatorAccount.token(EVERY_SCOPE);

    EXPECT_EQ(harness().get("/api/v1/games/" + theirs, operatorAccount.session)->statusCode(),
              drogon::k200OK);
    EXPECT_EQ(harness().get("/api/v1/games/" + theirs, secret)->statusCode(), drogon::k404NotFound);
    EXPECT_EQ(harness().adminGet("/admin/api/users", secret)->statusCode(), drogon::k403Forbidden);
}

/// One token per scope, holding every other one.
TEST(DeveloperTokenEndpointTest, EachScopeIsNeededForItsOwnPart) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto gameId = developer.game();
    const auto versionId = developer.version(gameId);
    const auto game = "/api/v1/games/" + gameId;
    const auto version = game + "/versions/" + versionId;
    const Json::Value nothing(Json::objectValue);

    const auto withField = [](const char* field, const Json::Value& value) {
        Json::Value body;
        body[field] = value;
        return body;
    };

    const auto noRead = developer.token(everyScopeBut("read"));
    expectMissingScope(harness().get("/api/v1/me/games", noRead), "read");
    expectMissingScope(harness().get(game, noRead), "read");

    const auto noProfile = developer.token(everyScopeBut("profile"));
    expectMissingScope(harness().patchJson("/api/v1/me/profile", withField("bio", "x"), noProfile),
                       "profile");
    expectMissingScope(harness().remove("/api/v1/me/avatar", noProfile), "profile");

    const auto noCreate = developer.token(everyScopeBut("games.create"));
    expectMissingScope(harness().postJson("/api/v1/games", withField("title", "x"), noCreate),
                       "games.create");

    const auto noEdit = developer.token(everyScopeBut("games.edit"));
    expectMissingScope(harness().patchJson(game, withField("title", "x"), noEdit), "games.edit");

    const auto noVisibility = developer.token(everyScopeBut("games.visibility"));
    expectMissingScope(harness().patchJson(game, withField("visibility", "public"), noVisibility),
                       "games.visibility");
    auto publicGame = withField("title", uniqueName("Already Public "));
    publicGame["visibility"] = "public";
    expectMissingScope(harness().postJson("/api/v1/games", publicGame, noVisibility),
                       "games.visibility");

    const auto noMedia = developer.token(everyScopeBut("media"));
    expectMissingScope(harness().postBinary(game + "/media", {{"kind", "cover"}}, "bytes", noMedia),
                       "media");

    const auto noDevlog = developer.token(everyScopeBut("devlog"));
    expectMissingScope(harness().postJson(game + "/patch-notes", nothing, noDevlog), "devlog");

    const auto noUpload = developer.token(everyScopeBut("builds.upload"));
    expectMissingScope(harness().postJson(game + "/versions", nothing, noUpload), "builds.upload");
    expectMissingScope(createBuild(gameId, versionId, noUpload), "builds.upload");
    expectMissingScope(harness().patchJson(version, withField("releaseNotes", "x"), noUpload),
                       "builds.upload");

    const auto noDelete = developer.token(everyScopeBut("delete"));
    expectMissingScope(harness().remove(game, noDelete), "delete");
    expectMissingScope(harness().remove(version, noDelete), "delete");
}

TEST(DeveloperTokenEndpointTest, WithoutThePublishScopeNothingReachesPlayers) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto gameId = developer.game("public");
    const auto live = developer.version(gameId, true);
    const auto draft = developer.version(gameId);
    const auto versions = "/api/v1/games/" + gameId + "/versions";
    const auto secret = developer.token(everyScopeBut("versions.publish"));

    Json::Value published;
    published["semver"] = "9.0.0";
    published["publish"] = true;
    expectMissingScope(harness().postJson(versions, published, secret), "versions.publish");

    Json::Value publish;
    publish["published"] = true;
    expectMissingScope(harness().patchJson(versions + "/" + draft, publish, secret),
                       "versions.publish");
    Json::Value withdraw;
    withdraw["published"] = false;
    expectMissingScope(harness().patchJson(versions + "/" + live, withdraw, secret),
                       "versions.publish");
    Json::Value notes;
    notes["releaseNotes"] = "rewritten";
    expectMissingScope(harness().patchJson(versions + "/" + live, notes, secret),
                       "versions.publish");
    EXPECT_EQ(harness().patchJson(versions + "/" + draft, notes, secret)->statusCode(),
              drogon::k200OK);
    expectMissingScope(createBuild(gameId, live, secret), "versions.publish");

    // Published while the upload was running: finishing it would put it in front of players.
    const auto created = createBuild(gameId, draft, secret);
    ASSERT_EQ(created->statusCode(), drogon::k201Created) << created->body();
    ASSERT_EQ(harness().patchJson(versions + "/" + draft, publish, developer.session)->statusCode(),
              drogon::k200OK);
    expectMissingScope(finishBuild(bodyOf(created)["id"].asString(), "raced", secret),
                       "versions.publish");
}

TEST(DeveloperTokenEndpointTest, AnUploadTokenMayGiveUpItsUploadAndNoFinishedBuild) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto gameId = developer.game();
    const auto versionId = developer.version(gameId);
    const auto secret = developer.token({"builds.upload"});

    const auto started = bodyOf(createBuild(gameId, versionId, secret))["id"].asString();
    EXPECT_EQ(harness().remove("/api/v1/builds/" + started, secret)->statusCode(),
              drogon::k204NoContent);
    const auto ready = readyBuild(gameId, versionId, "finished", secret);
    expectMissingScope(harness().remove("/api/v1/builds/" + ready, secret), "delete");
}

// ---------------------------------------------------------------------------
// Which games
// ---------------------------------------------------------------------------

TEST(DeveloperTokenEndpointTest, ATokenForOneGameDoesNotKnowTheOthers) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto allowed = developer.game();
    const auto other = developer.game("public");
    const auto otherVersion = developer.version(other);
    const auto otherBuild =
        bodyOf(createBuild(other, otherVersion, developer.session))["id"].asString();
    const auto secret = developer.token(EVERY_SCOPE, {allowed});
    const auto path = "/api/v1/games/" + other;

    const auto mine = bodyOf(harness().get("/api/v1/me/games", secret));
    ASSERT_EQ(mine["total"].asInt(), 1);
    EXPECT_EQ(mine["items"][0]["id"].asString(), allowed);

    Json::Value title;
    title["title"] = "renamed";
    Json::Value version;
    version["semver"] = "2.0.0";
    Json::Value note;
    note["title"] = "note";
    note["bodyMarkdown"] = "text";
    Json::Value blob;
    blob["sha256"] = sha256Hex("x");
    blob["size"] = 1;

    EXPECT_EQ(harness().get(path, secret)->statusCode(), drogon::k404NotFound);
    EXPECT_GE(harness().patchJson(path, title, secret)->statusCode(), drogon::k403Forbidden);
    EXPECT_GE(harness().remove(path, secret)->statusCode(), drogon::k403Forbidden);
    EXPECT_GE(harness().postJson(path + "/versions", version, secret)->statusCode(),
              drogon::k403Forbidden);
    EXPECT_GE(harness().remove(path + "/versions/" + otherVersion, secret)->statusCode(),
              drogon::k403Forbidden);
    EXPECT_GE(createBuild(other, otherVersion, secret)->statusCode(), drogon::k403Forbidden);
    EXPECT_GE(harness().postJson(path + "/patch-notes", note, secret)->statusCode(),
              drogon::k403Forbidden);
    EXPECT_GE(harness().get(path + "/media", secret)->statusCode(), drogon::k403Forbidden);
    EXPECT_GE(harness().remove("/api/v1/builds/" + otherBuild, secret)->statusCode(),
              drogon::k403Forbidden);
    EXPECT_GE(
        harness().postJson("/api/v1/builds/" + otherBuild + "/uploads", blob, secret)->statusCode(),
        drogon::k403Forbidden);
    EXPECT_EQ(scalar("SELECT title FROM games WHERE id = '" + other + "'").find("renamed"),
              std::string::npos);

    // The way round the check above: an upload the account started for the other game.
    const auto session = bodyOf(
        harness().postJson("/api/v1/builds/" + otherBuild + "/uploads", blob, developer.session));
    const auto upload = "/api/v1/uploads/" + session["id"].asString();
    EXPECT_EQ(harness().get(upload, secret)->statusCode(), drogon::k404NotFound);
    EXPECT_EQ(harness().patchBinary(upload, "x", 0, secret)->statusCode(), drogon::k404NotFound);
    EXPECT_EQ(harness().remove(upload, secret)->statusCode(), drogon::k404NotFound);
    EXPECT_EQ(harness().get(upload, developer.session)->statusCode(), drogon::k200OK);
}

TEST(DeveloperTokenEndpointTest, AGameMadeByALimitedTokenJoinsItsList) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto existing = developer.game();
    const auto secret =
        developer.createToken({"read", "games.create", "delete"}, {}, false)["secret"].asString();

    EXPECT_EQ(bodyOf(harness().get("/api/v1/me/games", secret))["total"].asInt(), 0);
    EXPECT_EQ(harness().get("/api/v1/games/" + existing, secret)->statusCode(),
              drogon::k404NotFound);

    Json::Value body;
    body["title"] = uniqueName("Made By Token ");
    const auto created = harness().postJson("/api/v1/games", body, secret);
    ASSERT_EQ(created->statusCode(), drogon::k201Created) << created->body();
    const auto path = "/api/v1/games/" + bodyOf(created)["id"].asString();
    EXPECT_EQ(harness().get(path, secret)->statusCode(), drogon::k200OK);

    // Deleting its only game must leave it with none, not with all.
    ASSERT_EQ(harness().remove(path, secret)->statusCode(), drogon::k204NoContent);
    EXPECT_EQ(bodyOf(harness().get("/api/v1/me/games", secret))["total"].asInt(), 0);
}

TEST(DeveloperTokenEndpointTest, ATokenDescribesItself) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto gameId = developer.game();
    const auto secret = developer.token({"builds.upload"}, {gameId});

    const auto response = harness().get("/api/v1/me/token", secret);
    ASSERT_EQ(response->statusCode(), drogon::k200OK) << response->body();
    const auto body = bodyOf(response);
    EXPECT_EQ(body["scopes"][0].asString(), "builds.upload");
    EXPECT_EQ(body["games"][0]["id"].asString(), gameId);
    EXPECT_GT(body["account"]["uploadQuotaBytes"].asInt64(), 0);
    EXPECT_FALSE(body.isMember("secret"));
    EXPECT_EQ(harness().get("/api/v1/me/token", developer.session)->statusCode(),
              drogon::k404NotFound);
}

// ---------------------------------------------------------------------------
// The trail
// ---------------------------------------------------------------------------

TEST(DeveloperTokenEndpointTest, EveryChangeATokenMakesNamesIt) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto developer = newDeveloper();
    const auto created = developer.createToken(EVERY_SCOPE);
    const auto secret = created["secret"].asString();

    Json::Value game;
    game["title"] = uniqueName("Audited ");
    const auto gameId = bodyOf(harness().postJson("/api/v1/games", game, secret))["id"].asString();
    const auto path = "/api/v1/games/" + gameId;
    Json::Value summary;
    summary["summary"] = "short";
    harness().patchJson(path, summary, secret);

    Json::Value note;
    note["title"] = "note";
    note["bodyMarkdown"] = "text";
    const auto noteId =
        bodyOf(harness().postJson(path + "/patch-notes", note, secret))["id"].asString();
    Json::Value publish;
    publish["published"] = true;
    harness().patchJson("/api/v1/patch-notes/" + noteId, publish, secret);
    harness().remove("/api/v1/patch-notes/" + noteId, secret);

    const std::string png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\0\1\0\0\0\1\x08\6\0\0\0", 29);
    const auto stored =
        harness().postBinary(path + "/media", {{"kind", "screenshot"}}, png, secret);
    ASSERT_EQ(stored->statusCode(), drogon::k201Created) << stored->body();
    const auto mediaId = bodyOf(stored)["id"].asString();
    Json::Value alt;
    alt["altText"] = "a picture";
    harness().patchJson("/api/v1/media/" + mediaId, alt, secret);
    harness().remove("/api/v1/media/" + mediaId, secret);

    Json::Value version;
    version["semver"] = "1.0.0";
    const auto versionId =
        bodyOf(harness().postJson(path + "/versions", version, secret))["id"].asString();
    const auto buildId = readyBuild(gameId, versionId, "audited", secret);
    harness().patchJson(path + "/versions/" + versionId, publish, secret);
    harness().remove("/api/v1/builds/" + buildId, secret);
    harness().remove(path + "/versions/" + versionId, secret);
    harness().remove(path, secret);

    Json::Value bio;
    bio["bio"] = "hello";
    harness().patchJson("/api/v1/me/profile", bio, secret);
    harness().remove("/api/v1/me/avatar", secret);

    EXPECT_EQ(scalar("SELECT string_agg(action, ',' ORDER BY id) FROM audit_log "
                     "WHERE metadata->>'tokenId' = '" +
                     created["id"].asString() + "' AND metadata->>'tokenName' = '" +
                     created["name"].asString() + "'"),
              "game.created,game.updated,patch_note.created,patch_note.updated,"
              "patch_note.deleted,media.created,media.updated,media.deleted,version.created,"
              "build.created,build.finalized,version.updated,build.deleted,version.deleted,"
              "game.deleted,profile.bio.changed,profile.picture.changed");

    // The same change from a session is not recorded.
    const auto bySession = developer.game();
    EXPECT_EQ(scalar("SELECT count(*) FROM audit_log WHERE entity_id = '" + bySession + "'"), "0");
}

// ---------------------------------------------------------------------------
// Replacing a build
// ---------------------------------------------------------------------------

struct Live {
    Developer developer;
    std::string gameId;
    std::string versionId;
    std::string buildId;

    Json::Value builds(const std::string& token) const {
        const auto detail = bodyOf(harness().get("/api/v1/games/" + gameId, token));
        Json::Value builds(Json::arrayValue);
        for (const auto& build : detail["builds"]) {
            if (build["versionId"].asString() == versionId) {
                builds.append(build);
            }
        }
        return builds;
    }
};

Live liveBuild() {
    Live live;
    live.developer = newDeveloper();
    live.gameId = live.developer.game("public");
    live.versionId = live.developer.version(live.gameId, true);
    live.buildId = readyBuild(live.gameId, live.versionId, "first", live.developer.session);
    return live;
}

TEST(BuildReplacementTest, TakesThePlaceOfTheOldBuildWhenItIsFinished) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto live = liveBuild();
    const auto& session = live.developer.session;
    const auto player = newDeveloper().session;

    EXPECT_EQ(createBuild(live.gameId, live.versionId, session)->statusCode(),
              drogon::k409Conflict);

    const auto started = createBuild(live.gameId, live.versionId, session, true);
    ASSERT_EQ(started->statusCode(), drogon::k201Created) << started->body();
    const auto nextId = bodyOf(started)["id"].asString();
    EXPECT_EQ(bodyOf(started)["replacesBuildId"].asString(), live.buildId);
    // Asking again goes on with the same one.
    EXPECT_EQ(bodyOf(createBuild(live.gameId, live.versionId, session, true))["id"].asString(),
              nextId);

    // Nothing has changed for players, who are not told about it either.
    ASSERT_EQ(live.builds(player).size(), 1U);
    EXPECT_EQ(live.builds(player)[0]["id"].asString(), live.buildId);
    EXPECT_EQ(live.builds(session).size(), 2U);

    const auto finished = finishBuild(nextId, "second", session);
    ASSERT_EQ(finished->statusCode(), drogon::k200OK) << finished->body();
    EXPECT_FALSE(bodyOf(finished).isMember("replacesBuildId"));

    ASSERT_EQ(live.builds(player).size(), 1U);
    EXPECT_EQ(live.builds(player)[0]["id"].asString(), nextId);
    EXPECT_EQ(scalar("SELECT count(*) FROM builds WHERE id = '" + live.buildId + "'"), "0");

    // A player who has the replaced build asks for the way from it to the new one.
    Json::Value update;
    update["fromBuildId"] = live.buildId;
    EXPECT_EQ(
        harness().postJson("/api/v1/builds/" + nextId + "/download", update, player)->statusCode(),
        drogon::k200OK);
}

/// The launcher offers the newest build of any published version.
TEST(BuildReplacementTest, OnALiveVersionItKeepsThePlaceInTimeOfTheOldOne) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto live = liveBuild();
    const auto& session = live.developer.session;
    const auto readyAt = live.builds(session)[0]["readyAt"].asString();
    ASSERT_FALSE(readyAt.empty());

    const auto nextId =
        bodyOf(createBuild(live.gameId, live.versionId, session, true))["id"].asString();
    const auto finished = finishBuild(nextId, "second", session);
    ASSERT_EQ(finished->statusCode(), drogon::k200OK) << finished->body();
    EXPECT_EQ(live.builds(session)[0]["id"].asString(), nextId);
    EXPECT_EQ(live.builds(session)[0]["readyAt"].asString(), readyAt);
}

TEST(BuildReplacementTest, AnAbandonedReplacementLeavesTheOldBuildAlone) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto live = liveBuild();
    const auto& session = live.developer.session;
    const auto nextId =
        bodyOf(createBuild(live.gameId, live.versionId, session, true))["id"].asString();

    // A manifest that names a file nobody uploaded.
    Json::Value file;
    file["path"] = "game.exe";
    file["sha256"] = sha256Hex("never uploaded");
    Json::Value manifest;
    manifest["files"].append(file);
    manifest["entrypoint"] = "game.exe";
    EXPECT_GE(harness()
                  .postJson("/api/v1/builds/" + nextId + "/manifest", manifest, session)
                  ->statusCode(),
              drogon::k400BadRequest);
    EXPECT_EQ(live.builds(newDeveloper().session)[0]["id"].asString(), live.buildId);

    ASSERT_EQ(harness().remove("/api/v1/builds/" + nextId, session)->statusCode(),
              drogon::k204NoContent);
    ASSERT_EQ(live.builds(session).size(), 1U);
    EXPECT_EQ(live.builds(session)[0]["id"].asString(), live.buildId);
}

TEST(BuildReplacementTest, SurvivesTheOldBuildBeingDeletedMeanwhile) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto live = liveBuild();
    const auto& session = live.developer.session;
    const auto nextId =
        bodyOf(createBuild(live.gameId, live.versionId, session, true))["id"].asString();

    ASSERT_EQ(harness().remove("/api/v1/builds/" + live.buildId, session)->statusCode(),
              drogon::k204NoContent);
    EXPECT_EQ(finishBuild(nextId, "second", session)->statusCode(), drogon::k200OK);
    EXPECT_EQ(live.builds(session).size(), 1U);
}

TEST(BuildReplacementTest, NeedsAFinishedBuildAndOnALiveVersionThePublishScope) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto live = liveBuild();
    const auto draft = live.developer.version(live.gameId);
    EXPECT_EQ(createBuild(live.gameId, draft, live.developer.session, true)->statusCode(),
              drogon::k409Conflict);

    expectMissingScope(createBuild(live.gameId,
                                   live.versionId,
                                   live.developer.token(everyScopeBut("versions.publish")),
                                   true),
                       "versions.publish");
}

} // namespace
