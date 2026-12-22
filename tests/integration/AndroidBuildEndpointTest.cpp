#include <gtest/gtest.h>

#include <drogon/HttpResponse.h>
#include <json/json.h>

#include <atomic>
#include <string>

#include "common/Hash.h"
#include "integration/AppHarness.h"
#include "support/SampleApk.h"

namespace {

using launcher::common::sha256Hex;
using launcher::testing::AppHarness;
using launcher::testing::sampleApk;

AppHarness& harness() {
    return *AppHarness::current();
}

Json::Value bodyOf(const drogon::HttpResponsePtr& response) {
    const auto json = response->getJsonObject();
    EXPECT_NE(json, nullptr) << "expected a JSON body";
    return json == nullptr ? Json::Value{} : *json;
}

std::string uniqueName(const std::string& prefix) {
    static std::atomic<int> counter{0};
    return prefix + std::to_string(counter.fetch_add(1));
}

/// A publisher with one public game, and the steps of publishing an Android build of it.
struct Publisher {
    Publisher() {
        const auto session =
            harness().createSessionWithRole(uniqueName("android") + "@android.test", "dev");
        token = session["accessToken"].asString();
        newGame();
    }

    void newGame() {
        Json::Value game;
        game["title"] = uniqueName("Android Title ");
        game["visibility"] = "public";
        const auto created = harness().postJson("/api/v1/games", game, token);
        EXPECT_EQ(created->statusCode(), drogon::k201Created) << created->body();
        gameId = bodyOf(created)["id"].asString();
    }

    drogon::HttpResponsePtr createBuild(const std::string& semver,
                                        const std::string& platform = "android",
                                        const std::string& architecture = "arm64") const {
        Json::Value version;
        version["semver"] = semver;
        version["publish"] = true;
        const auto versioned =
            harness().postJson("/api/v1/games/" + gameId + "/versions", version, token);
        EXPECT_EQ(versioned->statusCode(), drogon::k201Created) << versioned->body();

        Json::Value build;
        build["platform"] = platform;
        build["architecture"] = architecture;
        return harness().postJson("/api/v1/games/" + gameId + "/versions/" +
                                      bodyOf(versioned)["id"].asString() + "/builds",
                                  build,
                                  token);
    }

    void upload(const std::string& buildId, const std::string& content) const {
        Json::Value blob;
        blob["sha256"] = sha256Hex(content);
        blob["size"] = static_cast<Json::Int64>(content.size());
        const auto started =
            harness().postJson("/api/v1/builds/" + buildId + "/uploads", blob, token);
        if (started->statusCode() == drogon::k409Conflict) {
            return; // the server already holds this content
        }
        ASSERT_EQ(started->statusCode(), drogon::k201Created) << started->body();
        const auto sent = harness().patchBinary(
            "/api/v1/uploads/" + bodyOf(started)["id"].asString(), content, 0, token);
        ASSERT_EQ(sent->statusCode(), drogon::k200OK) << sent->body();
    }

    drogon::HttpResponsePtr finalize(const std::string& buildId,
                                     const std::string& content,
                                     const Json::Value& android) const {
        Json::Value file;
        file["path"] = "game.apk";
        file["sha256"] = sha256Hex(content);
        Json::Value body;
        body["files"].append(file);
        body["entrypoint"] = "game.apk";
        if (!android.isNull()) {
            body["android"] = android;
        }
        return harness().postJson("/api/v1/builds/" + buildId + "/manifest", body, token);
    }

    /// Everything from creating the version to the manifest, returning the last answer.
    drogon::HttpResponsePtr publish(const std::string& semver, const Json::Value& android) const {
        const auto created = createBuild(semver);
        EXPECT_EQ(created->statusCode(), drogon::k201Created) << created->body();
        const auto buildId = bodyOf(created)["id"].asString();
        const auto apk = sampleApk(gameId + semver);
        upload(buildId, apk);
        return finalize(buildId, apk, android);
    }

    std::string token;
    std::string gameId;
};

Json::Value details(const std::string& packageName, int versionCode, char signer = 'a') {
    Json::Value android;
    android["packageName"] = packageName;
    android["versionCode"] = versionCode;
    android["minSdk"] = 26;
    android["targetSdk"] = 35;
    android["signerSha256"] = std::string(64, signer);
    return android;
}

std::string uniquePackage() {
    return uniqueName("com.example.game");
}

TEST(AndroidBuildEndpointTest, PublishesAnApkAndServesItsDetails) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher publisher;
    const auto name = uniquePackage();

    const auto finalized = publisher.publish("1.0.0", details(name, 7));
    ASSERT_EQ(finalized->statusCode(), drogon::k200OK) << finalized->body();
    EXPECT_EQ(bodyOf(finalized)["android"]["packageName"].asString(), name);

    const auto detail = bodyOf(harness().get(
        "/api/v1/games/" + publisher.gameId + "?platforms=windows,linux,android", publisher.token));
    ASSERT_EQ(detail["builds"].size(), 1U);
    const auto& build = detail["builds"][0];
    EXPECT_EQ(build["platform"].asString(), "android");
    EXPECT_EQ(build["android"]["versionCode"].asInt(), 7);
    EXPECT_EQ(build["android"]["minSdk"].asInt(), 26);
    EXPECT_EQ(build["android"]["targetSdk"].asInt(), 35);
    EXPECT_EQ(build["android"]["signerSha256"].asString(), std::string(64, 'a'));
}

// Launchers up to 0.1.0 fail to read the whole page when a build names a platform they do not
// know, so a client that does not say it knows Android is never shown one.
TEST(AndroidBuildEndpointTest, HidesAndroidBuildsFromALauncherThatDidNotAskForThem) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher publisher;
    ASSERT_EQ(publisher.publish("1.0.0", details(uniquePackage(), 1))->statusCode(),
              drogon::k200OK);

    const auto path = "/api/v1/games/" + publisher.gameId;
    const auto old = bodyOf(harness().get(path, publisher.token));
    EXPECT_EQ(old["builds"].size(), 0U);
    EXPECT_EQ(old["versions"].size(), 1U) << "the version itself is not a secret";

    EXPECT_EQ(
        bodyOf(harness().get(path + "?platforms=windows,linux", publisher.token))["builds"].size(),
        0U);
}

TEST(AndroidBuildEndpointTest, RefusesAnArchitectureNoPhoneBuildUses) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher publisher;

    EXPECT_EQ(publisher.createBuild("1.0.0", "android", "x64")->statusCode(),
              drogon::k422UnprocessableEntity);
}

TEST(AndroidBuildEndpointTest, RequiresTheDetailsForAndroidAndRefusesThemElsewhere) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher publisher;

    EXPECT_EQ(publisher.publish("1.0.0", Json::Value::null)->statusCode(),
              drogon::k422UnprocessableEntity);

    const auto desktop = bodyOf(publisher.createBuild("2.0.0", "windows", "x64"));
    const auto apk = sampleApk(publisher.gameId + "desktop");
    publisher.upload(desktop["id"].asString(), apk);
    EXPECT_EQ(publisher.finalize(desktop["id"].asString(), apk, details(uniquePackage(), 1))
                  ->statusCode(),
              drogon::k422UnprocessableEntity);
}

TEST(AndroidBuildEndpointTest, RefusesAFileThatIsNotAnApk) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher publisher;
    const auto buildId = bodyOf(publisher.createBuild("1.0.0"))["id"].asString();
    const auto impostor = "an executable called game.apk by " + publisher.gameId;
    publisher.upload(buildId, impostor);

    const auto refused = publisher.finalize(buildId, impostor, details(uniquePackage(), 1));

    EXPECT_EQ(refused->statusCode(), drogon::k422UnprocessableEntity) << refused->body();
}

TEST(AndroidBuildEndpointTest, RefusesAnUpdateAPhoneCouldNotInstall) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher publisher;
    const auto name = uniquePackage();
    ASSERT_EQ(publisher.publish("1.0.0", details(name, 10))->statusCode(), drogon::k200OK);

    EXPECT_EQ(publisher.publish("1.1.0", details(name, 10))->statusCode(), drogon::k409Conflict);
    EXPECT_EQ(publisher.publish("1.2.0", details(name, 11, 'b'))->statusCode(),
              drogon::k409Conflict);
    EXPECT_EQ(publisher.publish("1.3.0", details(uniquePackage(), 11))->statusCode(),
              drogon::k409Conflict);
    EXPECT_EQ(publisher.publish("1.4.0", details(name, 11))->statusCode(), drogon::k200OK);
}

TEST(AndroidBuildEndpointTest, APackageBelongsToOneGameUntilItsBuildsAreGone) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher first;
    const Publisher second;
    const auto name = uniquePackage();
    const auto published = first.publish("1.0.0", details(name, 1));
    ASSERT_EQ(published->statusCode(), drogon::k200OK);

    const auto refused = second.publish("1.0.0", details(name, 1));
    EXPECT_EQ(refused->statusCode(), drogon::k409Conflict) << refused->body();

    ASSERT_EQ(harness()
                  .remove("/api/v1/builds/" + bodyOf(published)["id"].asString(), first.token)
                  ->statusCode(),
              drogon::k204NoContent);
    EXPECT_EQ(second.publish("2.0.0", details(name, 1))->statusCode(), drogon::k200OK);
}

// The service checks first, for the message. This is the guarantee behind it.
TEST(AndroidBuildEndpointTest, TheDatabaseItselfRefusesASharedPackage) {
    LAUNCHER_REQUIRE_DATABASE();
    const Publisher first;
    const Publisher second;
    const auto name = uniquePackage();
    ASSERT_EQ(first.publish("1.0.0", details(name, 1))->statusCode(), drogon::k200OK);
    ASSERT_EQ(second.publish("1.0.0", details(uniquePackage(), 1))->statusCode(), drogon::k200OK);

    EXPECT_ANY_THROW(harness().database().exec("UPDATE android_build_details SET package_name = '" +
                                               name + "' WHERE game_id = '" + second.gameId +
                                               "'::uuid"));
}

TEST(AndroidBuildEndpointTest, ExploreCanBeNarrowedToOnePlatform) {
    LAUNCHER_REQUIRE_DATABASE();
    Publisher publisher;
    ASSERT_EQ(publisher.publish("1.0.0", details(uniquePackage(), 1))->statusCode(),
              drogon::k200OK);
    const auto onAndroid = publisher.gameId;
    publisher.newGame();
    const auto withNothing = publisher.gameId;

    const auto listed = bodyOf(
        harness().get("/api/v1/games?platform=android&sort=recent&pageSize=100", publisher.token));

    bool found = false;
    for (const auto& game : listed["items"]) {
        EXPECT_NE(game["id"].asString(), withNothing);
        if (game["id"].asString() == onAndroid) {
            found = true;
            ASSERT_EQ(game["platforms"].size(), 1U);
            EXPECT_EQ(game["platforms"][0].asString(), "android");
        }
    }
    EXPECT_TRUE(found);

    EXPECT_EQ(harness().get("/api/v1/games?platform=amiga", publisher.token)->statusCode(),
              drogon::k422UnprocessableEntity);
}

} // namespace
