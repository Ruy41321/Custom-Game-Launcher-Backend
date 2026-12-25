#include <gtest/gtest.h>

#include <drogon/HttpResponse.h>
#include <json/json.h>

#include <atomic>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

#include "integration/AppHarness.h"

namespace {

using launcher::testing::AppHarness;

AppHarness& harness() {
    return *AppHarness::current();
}

/// Unique across test processes too: these run in parallel against databases of their own, but
/// a name also has to be found by search among whatever other tests left behind.
std::string unique(const std::string& prefix) {
    static std::atomic<int> counter{0};
    return prefix + std::to_string(counter.fetch_add(1));
}

Json::Value bodyOf(const drogon::HttpResponsePtr& response) {
    EXPECT_NE(response, nullptr);
    const auto json = response->getJsonObject();
    EXPECT_NE(json, nullptr) << "expected a JSON body";
    return json == nullptr ? Json::Value{} : *json;
}

std::string tokenOf(const Json::Value& session) {
    return session["accessToken"].asString();
}

std::string idOf(const Json::Value& session) {
    return session["user"]["id"].asString();
}

Json::Value publisher() {
    return harness().createSessionWithRole(unique("publisher") + "@example.test", "dev");
}

Json::Value player() {
    return harness().createVerifiedSession(unique("reader") + "@example.test");
}

Json::Value publish(const Json::Value& session,
                    const std::string& title,
                    const std::string& category = {},
                    const std::string& visibility = "public") {
    Json::Value body;
    body["title"] = title;
    body["visibility"] = visibility;
    if (!category.empty()) {
        body["category"] = category;
    }
    const auto response = harness().postJson("/api/v1/games", body, tokenOf(session));
    EXPECT_EQ(response->statusCode(), drogon::k201Created) << response->body();
    return bodyOf(response);
}

std::vector<std::string> titlesAt(const std::string& path, const Json::Value& session) {
    const auto page = bodyOf(harness().get(path, tokenOf(session)));
    std::vector<std::string> titles;
    for (const auto& item : page["items"]) {
        titles.push_back(item["title"].asString());
    }
    EXPECT_EQ(page["total"].asInt64(), static_cast<Json::Int64>(titles.size()));
    return titles;
}

using Titles = std::vector<std::string>;

drogon::HttpResponsePtr setBio(const Json::Value& session, const std::string& bio) {
    Json::Value body;
    body["bio"] = bio;
    return harness().patchJson("/api/v1/me/profile", body, tokenOf(session));
}

std::string png(const std::string& suffix) {
    return std::string("\x89PNG\r\n\x1a\n", 8) + suffix;
}

drogon::HttpResponsePtr setAvatar(const Json::Value& session, const std::string& bytes) {
    return harness().postBinary("/api/v1/me/avatar", {}, bytes, tokenOf(session));
}

std::filesystem::path fileBehind(const std::string& url) {
    const std::string base = "http://files.test/media/";
    EXPECT_EQ(url.rfind(base, 0), 0U) << url;
    return harness().mediaRoot() / url.substr(base.size());
}

// ---------------------------------------------------------------------------
// Categories
// ---------------------------------------------------------------------------

TEST(PublisherEndpointTest, ExploreShowsGamesUnlessAskedForMore) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    publish(owner, "Quokka Game");
    const auto tool = publish(owner, "Quokka Tool", "other");
    EXPECT_EQ(tool["category"].asString(), "other");

    const std::string search = "/api/v1/games?sort=title&search=Quokka";
    EXPECT_EQ(titlesAt(search, owner), (Titles{"Quokka Game"}));
    EXPECT_EQ(titlesAt(search + "&category=game", owner), (Titles{"Quokka Game"}));
    EXPECT_EQ(titlesAt(search + "&category=other", owner), (Titles{"Quokka Tool"}));
    EXPECT_EQ(titlesAt(search + "&category=all", owner), (Titles{"Quokka Game", "Quokka Tool"}));
    EXPECT_EQ(harness().get(search + "&category=tools", tokenOf(owner))->statusCode(),
              drogon::k422UnprocessableEntity);
}

TEST(PublisherEndpointTest, OtherProductsAreStillReachableEverywhereElse) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto tool = publish(owner, "Reachable Tool", "other");
    const auto id = tool["id"].asString();

    EXPECT_EQ(titlesAt("/api/v1/me/games", owner), (Titles{"Reachable Tool"}));
    EXPECT_EQ(harness().get("/api/v1/games/" + id, tokenOf(owner))->statusCode(), drogon::k200OK);
    ASSERT_EQ(harness().put("/api/v1/library/" + id, tokenOf(owner))->statusCode(), drogon::k200OK);
    const auto library = bodyOf(harness().get("/api/v1/library", tokenOf(owner)));
    ASSERT_EQ(library["items"].size(), 1U);
    EXPECT_EQ(library["items"][0]["category"].asString(), "other");
}

TEST(PublisherEndpointTest, ACategoryCanBeCorrectedAndAnUnknownOneIsRefused) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto path = "/api/v1/games/" + publish(owner, "Misfiled")["id"].asString();

    Json::Value change;
    change["category"] = "other";
    EXPECT_EQ(bodyOf(harness().patchJson(path, change, tokenOf(owner)))["category"].asString(),
              "other");

    Json::Value unrelated;
    unrelated["summary"] = "Still a tool";
    EXPECT_EQ(bodyOf(harness().patchJson(path, unrelated, tokenOf(owner)))["category"].asString(),
              "other");

    change["category"] = "tool";
    EXPECT_EQ(harness().patchJson(path, change, tokenOf(owner))->statusCode(),
              drogon::k422UnprocessableEntity);
}

// ---------------------------------------------------------------------------
// Tags and featured games
// ---------------------------------------------------------------------------

Json::Value tagged(std::initializer_list<const char*> tags) {
    Json::Value body;
    body["tags"] = Json::Value(Json::arrayValue);
    for (const auto* tag : tags) {
        body["tags"].append(tag);
    }
    return body;
}

TEST(PublisherEndpointTest, TagsAreSavedAndNarrowEveryList) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto both = "/api/v1/games/" + publish(owner, "Numbat Both")["id"].asString();
    const auto one = "/api/v1/games/" + publish(owner, "Numbat One")["id"].asString();
    publish(owner, "Numbat None");

    auto created = tagged({"puzzle"});
    created["title"] = "Numbat Created";
    created["visibility"] = "public";
    EXPECT_EQ(bodyOf(harness().postJson("/api/v1/games", created, tokenOf(owner)))["tags"],
              created["tags"]);

    const auto saved = bodyOf(harness().patchJson(both, tagged({"rpg", "co-op"}), tokenOf(owner)));
    EXPECT_EQ(saved["tags"], tagged({"rpg", "co-op"})["tags"]);
    harness().patchJson(one, tagged({"rpg"}), tokenOf(owner));

    const std::string search = "/api/v1/games?sort=title&search=Numbat&tags=";
    EXPECT_EQ(titlesAt(search + "rpg", owner), (Titles{"Numbat Both", "Numbat One"}));
    EXPECT_EQ(titlesAt(search + "rpg,co-op", owner), (Titles{"Numbat Both"}));
    EXPECT_EQ(titlesAt(search, owner).size(), 4U);
    EXPECT_EQ(titlesAt("/api/v1/me/games?tags=co-op", owner), (Titles{"Numbat Both"}));
    EXPECT_EQ(harness().get(search + "nonsense", tokenOf(owner))->statusCode(),
              drogon::k422UnprocessableEntity);

    // An unrelated change leaves them alone, and an empty list clears them.
    Json::Value unrelated;
    unrelated["summary"] = "New words";
    EXPECT_EQ(bodyOf(harness().patchJson(both, unrelated, tokenOf(owner)))["tags"].size(), 2U);
    EXPECT_EQ(bodyOf(harness().patchJson(both, tagged({}), tokenOf(owner)))["tags"].size(), 0U);
    EXPECT_EQ(harness().patchJson(both, tagged({"nonsense"}), tokenOf(owner))->statusCode(),
              drogon::k422UnprocessableEntity);
}

TEST(PublisherEndpointTest, OnlyAnOperatorChoosesTheFeaturedGames) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto admin =
        harness().createSessionWithRole(unique("curator") + "@example.test", "admin");
    const auto first = publish(owner, "Bilby First")["id"].asString();
    const auto second = publish(owner, "Bilby Second")["id"].asString();
    publish(owner, "Bilby Ordinary");
    const auto route = [](const std::string& id) { return "/api/v1/games/" + id + "/featured"; };
    const std::string featured = "/api/v1/games?featured=true&category=all&search=Bilby";

    EXPECT_EQ(harness().put(route(first), tokenOf(owner))->statusCode(), drogon::k403Forbidden);
    EXPECT_EQ(titlesAt(featured, owner), Titles{});

    EXPECT_TRUE(bodyOf(harness().put(route(first), tokenOf(admin)))["featured"].asBool());
    harness().put(route(second), tokenOf(admin));
    harness().put(route(second), tokenOf(admin));
    EXPECT_EQ(titlesAt(featured, player()), (Titles{"Bilby Second", "Bilby First"}))
        << "the latest choice comes first";

    EXPECT_EQ(harness().remove(route(second), tokenOf(owner))->statusCode(), drogon::k403Forbidden);
    EXPECT_FALSE(bodyOf(harness().remove(route(second), tokenOf(admin)))["featured"].asBool());
    EXPECT_EQ(titlesAt(featured, player()), (Titles{"Bilby First"}));
    EXPECT_EQ(harness().database().scalarInt(
                  "SELECT count(*) FROM audit_log WHERE entity_type = 'game' AND entity_id = '" +
                  second + "' AND actor_user_id = '" + idOf(admin) + "'"),
              2)
        << "once for each change, and nothing for the repeat";

    // Withdrawn from the catalog, it leaves the front page by itself.
    Json::Value hide;
    hide["visibility"] = "unlisted";
    harness().patchJson("/api/v1/games/" + first, hide, tokenOf(owner));
    EXPECT_EQ(titlesAt(featured, player()), Titles{});
}

// ---------------------------------------------------------------------------
// The list and the page
// ---------------------------------------------------------------------------

TEST(PublisherEndpointTest, APublisherAppearsOnlyOnceSomethingIsPublic) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto reader = player();
    const auto page = "/api/v1/publishers/" + idOf(owner);
    publish(owner, "Hidden Draft", "game", "draft");
    publish(owner, "Hidden Link", "game", "unlisted");

    EXPECT_EQ(harness().get(page, tokenOf(reader))->statusCode(), drogon::k404NotFound);
    EXPECT_EQ(harness().get(page + "/products", tokenOf(reader))->statusCode(),
              drogon::k404NotFound);

    publish(owner, "Shown Game");
    publish(owner, "Shown Tool", "other");

    const auto profile = bodyOf(harness().get(page, tokenOf(reader)));
    EXPECT_EQ(profile["id"].asString(), idOf(owner));
    EXPECT_EQ(profile["displayName"], owner["user"]["displayName"]);
    EXPECT_EQ(profile["bio"].asString(), "");
    EXPECT_EQ(profile["avatarUrl"].asString(), "");
    EXPECT_EQ(profile["gameCount"].asInt(), 1) << "drafts and unlisted games are not counted";
    EXPECT_EQ(profile["otherCount"].asInt(), 1);
    EXPECT_FALSE(profile.isMember("email"));

    // The publisher sees what everybody sees.
    const auto products = page + "/products?sort=title";
    EXPECT_EQ(titlesAt(products, owner), (Titles{"Shown Game", "Shown Tool"}));
    EXPECT_EQ(titlesAt(products + "&category=other", reader), (Titles{"Shown Tool"}));
    EXPECT_EQ(titlesAt(products + "&category=game", reader), (Titles{"Shown Game"}));
}

TEST(PublisherEndpointTest, TheListIsSearchableSortedAndPaged) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto reader = player();
    for (const auto* name : {"wombat b", "Wombat A", "Wombat C"}) {
        const auto owner = publisher();
        harness().database().exec("UPDATE users SET display_name = '" + std::string(name) +
                                  "' WHERE id = '" + idOf(owner) + "'");
        publish(owner, unique("Wombat Product "));
    }

    const auto page = bodyOf(
        harness().get("/api/v1/publishers?search=wombat&pageSize=2&page=1", tokenOf(reader)));
    EXPECT_EQ(page["total"].asInt(), 3);
    ASSERT_EQ(page["items"].size(), 2U);
    EXPECT_EQ(page["items"][0]["displayName"].asString(), "Wombat A");
    EXPECT_EQ(page["items"][1]["displayName"].asString(), "wombat b");

    const auto rest = bodyOf(
        harness().get("/api/v1/publishers?search=wombat&pageSize=2&page=2", tokenOf(reader)));
    ASSERT_EQ(rest["items"].size(), 1U);
    EXPECT_EQ(rest["items"][0]["displayName"].asString(), "Wombat C");
}

TEST(PublisherEndpointTest, NobodyIsReadWithoutSigningInOrByAMalformedId) {
    LAUNCHER_REQUIRE_DATABASE();
    EXPECT_EQ(harness().get("/api/v1/publishers")->statusCode(), drogon::k401Unauthorized);
    EXPECT_EQ(harness().get("/api/v1/publishers/nobody", tokenOf(player()))->statusCode(),
              drogon::k404NotFound);
}

// ---------------------------------------------------------------------------
// The profile
// ---------------------------------------------------------------------------

TEST(PublisherEndpointTest, APublisherWritesTheirOwnDescription) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    publish(owner, "Described");

    ASSERT_EQ(setBio(owner, "  Small games.\nMade at night.  ")->statusCode(), drogon::k200OK);

    const auto seen = bodyOf(harness().get("/api/v1/publishers/" + idOf(owner), tokenOf(player())));
    EXPECT_EQ(seen["bio"].asString(), "Small games.\nMade at night.");

    const auto refused = setBio(owner, std::string(301, 'x'));
    EXPECT_EQ(refused->statusCode(), drogon::k422UnprocessableEntity);
    EXPECT_EQ(bodyOf(refused)["rule"].asString(), "bio_too_long");
}

TEST(PublisherEndpointTest, APlayerHasNoProfileToEdit) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto reader = player();
    EXPECT_EQ(setBio(reader, "hello")->statusCode(), drogon::k403Forbidden);
    EXPECT_EQ(setAvatar(reader, png("p"))->statusCode(), drogon::k403Forbidden);
    EXPECT_EQ(harness().get("/api/v1/me/profile", tokenOf(reader))->statusCode(),
              drogon::k403Forbidden);
}

TEST(PublisherEndpointTest, AnAvatarIsStoredReplacedAndRemoved) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    ASSERT_EQ(setBio(owner, "Kept")->statusCode(), drogon::k200OK);

    const auto first = bodyOf(setAvatar(owner, png("avatar one")))["avatarUrl"].asString();
    EXPECT_TRUE(std::filesystem::is_regular_file(fileBehind(first)));

    // The same picture again must not delete the file it just stored.
    ASSERT_EQ(setAvatar(owner, png("avatar one"))->statusCode(), drogon::k200OK);
    EXPECT_TRUE(std::filesystem::is_regular_file(fileBehind(first)));

    const auto second = bodyOf(setAvatar(owner, png("avatar two")))["avatarUrl"].asString();
    EXPECT_FALSE(std::filesystem::exists(fileBehind(first)));

    ASSERT_EQ(harness().remove("/api/v1/me/avatar", tokenOf(owner))->statusCode(),
              drogon::k204NoContent);
    EXPECT_FALSE(std::filesystem::exists(fileBehind(second)));

    const auto left = bodyOf(harness().get("/api/v1/me/profile", tokenOf(owner)));
    EXPECT_EQ(left["avatarUrl"].asString(), "");
    EXPECT_EQ(left["bio"].asString(), "Kept");
}

TEST(PublisherEndpointTest, AnAvatarIsAPictureAndNotTooLarge) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    for (const auto& body : {std::string{}, std::string{"<svg/>"}, png(std::string(8192, 'x'))}) {
        EXPECT_EQ(setAvatar(owner, body)->statusCode(), drogon::k422UnprocessableEntity);
    }
}

/// One file, two uses. Whichever goes first must leave it for the other.
TEST(PublisherEndpointTest, APictureSharedWithACoverSurvivesEitherOfThem) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto token = tokenOf(owner);
    const auto game = publish(owner, "Shared Picture")["id"].asString();
    const auto addCover = [&] {
        return bodyOf(harness().postBinary(
            "/api/v1/games/" + game + "/media", {{"kind", "cover"}}, png("shared"), token));
    };
    const auto cover = addCover();
    const auto file = fileBehind(cover["url"].asString());
    ASSERT_EQ(setAvatar(owner, png("shared"))->statusCode(), drogon::k200OK);

    harness().remove("/api/v1/media/" + cover["id"].asString(), token);
    EXPECT_TRUE(std::filesystem::is_regular_file(file)) << "still the avatar";

    addCover();
    harness().remove("/api/v1/me/avatar", token);
    EXPECT_TRUE(std::filesystem::is_regular_file(file)) << "still the cover";
}

// ---------------------------------------------------------------------------
// Erasure and moderation
// ---------------------------------------------------------------------------

TEST(PublisherEndpointTest, AnErasureTakesTheProfileAndLeavesTheProducts) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto reader = player();
    publish(owner, "Left Behind");
    ASSERT_EQ(setBio(owner, "Personal words")->statusCode(), drogon::k200OK);
    const auto avatar = bodyOf(setAvatar(owner, png("leaving")))["avatarUrl"].asString();

    Json::Value request;
    request["password"] = "correct horse battery staple";
    ASSERT_EQ(harness().postJson("/api/v1/me/deletion", request, tokenOf(owner))->statusCode(),
              drogon::k204NoContent);

    EXPECT_FALSE(std::filesystem::exists(fileBehind(avatar)));
    const auto page = "/api/v1/publishers/" + idOf(owner);
    const auto left = bodyOf(harness().get(page, tokenOf(reader)));
    EXPECT_EQ(left["displayName"].asString(), "Deleted account");
    EXPECT_EQ(left["bio"].asString(), "");
    EXPECT_EQ(titlesAt(page + "/products", reader), (Titles{"Left Behind"}));

    const auto listed =
        bodyOf(harness().get("/api/v1/publishers?search=Deleted&pageSize=100", tokenOf(reader)));
    EXPECT_EQ(listed["items"].size(), 0U) << "an anonymous name is not somebody to browse";

    // The access token is good for a few more minutes and must not write anything back.
    EXPECT_EQ(setBio(owner, "Still here")->statusCode(), drogon::k401Unauthorized);
    EXPECT_EQ(setAvatar(owner, png("leaving"))->statusCode(), drogon::k401Unauthorized);
    EXPECT_FALSE(std::filesystem::exists(fileBehind(avatar)));
}

TEST(PublisherEndpointTest, AnOperatorCanRemoveAProfileAndItIsRecorded) {
    LAUNCHER_REQUIRE_DATABASE();
    const auto owner = publisher();
    const auto admin =
        harness().createSessionWithRole(unique("moderator") + "@example.test", "admin");
    publish(owner, "Moderated");
    setBio(owner, "Something offensive");
    const auto avatar = bodyOf(setAvatar(owner, png("offensive")))["avatarUrl"].asString();
    const auto path = "/admin/api/users/" + idOf(owner) + "/profile";

    EXPECT_EQ(bodyOf(harness().adminGet(path, tokenOf(admin)))["bio"].asString(),
              "Something offensive");
    EXPECT_EQ(harness().adminRemove(path, tokenOf(owner))->statusCode(), drogon::k403Forbidden);
    EXPECT_EQ(harness().remove(path, tokenOf(admin))->statusCode(), drogon::k404NotFound)
        << "the public listener has no such route";

    ASSERT_EQ(harness().adminRemove(path, tokenOf(admin))->statusCode(), drogon::k204NoContent);
    // Repeating it is harmless and records nothing new.
    ASSERT_EQ(harness().adminRemove(path, tokenOf(admin))->statusCode(), drogon::k204NoContent);

    EXPECT_FALSE(std::filesystem::exists(fileBehind(avatar)));
    const auto left = bodyOf(harness().get("/api/v1/publishers/" + idOf(owner), tokenOf(player())));
    EXPECT_EQ(left["bio"].asString(), "");
    EXPECT_EQ(left["gameCount"].asInt(), 1);
    EXPECT_EQ(harness().database().scalarInt(
                  "SELECT count(*) FROM audit_log WHERE action = 'user.profile.cleared'"
                  " AND entity_id = '" +
                  idOf(owner) + "' AND actor_user_id = '" + idOf(admin) + "'"),
              1);
}

} // namespace
