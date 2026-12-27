#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

#include "domain/AndroidBuild.h"
#include "storage/ApkArchive.h"
#include "support/SampleApk.h"
#include "support/TemporaryDirectory.h"

namespace {

using launcher::common::ErrorCode;
using launcher::domain::AndroidPackage;
using launcher::domain::AndroidRelease;
using launcher::domain::ManifestEntry;
using launcher::domain::validateAndroidManifest;
using launcher::domain::validateAndroidPackage;
using launcher::domain::validateAndroidUpdate;
using launcher::storage::looksLikeApk;
using launcher::testing::sampleApk;

AndroidPackage package(int64_t versionCode = 1) {
    return AndroidPackage{"com.example.game", versionCode, 26, 35, std::string(64, 'a')};
}

AndroidRelease release(std::string buildId, int minor, int64_t versionCode) {
    return AndroidRelease{std::move(buildId), package(versionCode), 1, minor, 0};
}

TEST(AndroidUpdateTest, AReplacementIsComparedWithWhatPhonesHave) {
    const std::vector<AndroidRelease> existing{
        release("a", 1, 10), release("b", 2, 20), release("c", 3, 30)};

    auto draft = release("new", 2, 20);
    draft.replacesBuildId = "b";
    EXPECT_TRUE(validateAndroidUpdate(draft, existing).ok()) << "nobody has the draft";

    auto live = draft;
    live.replacesPublished = true;
    EXPECT_FALSE(validateAndroidUpdate(live, existing).ok()) << "phones would keep the old one";
    live.package.versionCode = 21;
    EXPECT_TRUE(validateAndroidUpdate(live, existing).ok());
    live.package.versionCode = 30;
    EXPECT_FALSE(validateAndroidUpdate(live, existing).ok()) << "the next version has it";

    draft.package.signerSha256 = std::string(64, 'b');
    EXPECT_FALSE(validateAndroidUpdate(draft, existing).ok()) << "the key never changes";
}

TEST(AndroidPackageTest, AcceptsAnOrdinaryPackage) {
    EXPECT_TRUE(validateAndroidPackage(package()).ok());
}

TEST(AndroidPackageTest, RefusesNamesAndroidWouldNotInstall) {
    for (const auto* name : {"",
                             "game",
                             "com..game",
                             "com.example.",
                             ".com.example",
                             "com.1game",
                             "com.ex-ample",
                             "com.example.g\xc3\xa0me",
                             "com.example/game"}) {
        auto candidate = package();
        candidate.packageName = name;
        EXPECT_FALSE(validateAndroidPackage(candidate).ok()) << name;
    }
}

TEST(AndroidPackageTest, RefusesNumbersOutOfRange) {
    EXPECT_FALSE(validateAndroidPackage(package(0)).ok());
    EXPECT_FALSE(validateAndroidPackage(package(2100000001)).ok());

    auto inverted = package();
    inverted.targetSdk = inverted.minSdk - 1;
    EXPECT_FALSE(validateAndroidPackage(inverted).ok());

    auto unsignedBuild = package();
    unsignedBuild.signerSha256 = "nobody";
    EXPECT_FALSE(validateAndroidPackage(unsignedBuild).ok());
}

TEST(AndroidManifestTest, IsExactlyOneApk) {
    const ManifestEntry apk{"game.apk", std::string(64, 'b'), 1, false};
    const ManifestEntry other{"readme.txt", std::string(64, 'c'), 1, false};

    EXPECT_TRUE(validateAndroidManifest({apk}, "game.apk", "").ok());
    EXPECT_FALSE(validateAndroidManifest({}, "game.apk", "").ok());
    EXPECT_FALSE(validateAndroidManifest({apk, other}, "game.apk", "").ok());
    EXPECT_FALSE(validateAndroidManifest({other}, "readme.txt", "").ok());
    EXPECT_FALSE(validateAndroidManifest({apk}, "game.apk", "--fullscreen").ok());
}

TEST(AndroidUpdateTest, VersionCodesMustFollowTheVersions) {
    const std::vector<AndroidRelease> existing{release("a", 1, 10), release("c", 3, 30)};

    EXPECT_TRUE(validateAndroidUpdate(release("b", 2, 20), existing).ok());
    EXPECT_TRUE(validateAndroidUpdate(release("d", 4, 31), existing).ok());
    EXPECT_FALSE(validateAndroidUpdate(release("d", 4, 30), existing).ok()) << "not greater";
    EXPECT_FALSE(validateAndroidUpdate(release("b", 2, 10), existing).ok());
    EXPECT_FALSE(validateAndroidUpdate(release("b", 2, 30), existing).ok())
        << "1.3.0 could never replace it";
}

TEST(AndroidUpdateTest, KeepsOnePackageAndOneSigner) {
    const std::vector<AndroidRelease> existing{release("a", 1, 10)};

    auto renamed = release("b", 2, 20);
    renamed.package.packageName = "com.example.other";
    const auto refused = validateAndroidUpdate(renamed, existing);
    ASSERT_FALSE(refused.ok());
    EXPECT_EQ(refused.error().code, ErrorCode::Conflict);

    auto resigned = release("b", 2, 20);
    resigned.package.signerSha256 = std::string(64, 'f');
    EXPECT_FALSE(validateAndroidUpdate(resigned, existing).ok());
}

class ApkArchiveTest : public ::testing::Test {
  protected:
    bool check(const std::string& content) {
        const auto path = directory_.path() / "candidate";
        std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
        return looksLikeApk(path);
    }

  private:
    launcher::testing::TemporaryDirectory directory_;
};

TEST_F(ApkArchiveTest, RecognisesAnArchiveWithAnAndroidManifest) {
    EXPECT_TRUE(check(sampleApk()));
    EXPECT_TRUE(check(sampleApk("a trailing comment")));
}

TEST_F(ApkArchiveTest, RefusesEverythingElse) {
    EXPECT_FALSE(check(""));
    EXPECT_FALSE(check("MZ this is a desktop executable, not an application package"));
    EXPECT_FALSE(check(sampleApk({}, "readme.txt"))) << "an ordinary zip";
    EXPECT_FALSE(looksLikeApk("/nowhere/at/all.apk"));
}

// Every prefix of a valid archive, and the archive with each byte of its directory saturated:
// neither may read outside the buffer. The sanitizers and the bounds are the assertion.
TEST_F(ApkArchiveTest, SurvivesTruncatedAndCorruptDirectories) {
    const auto whole = sampleApk();
    for (std::size_t length = 0; length < whole.size(); ++length) {
        EXPECT_FALSE(check(whole.substr(0, length))) << length;
    }
    for (std::size_t index = 0; index < whole.size(); ++index) {
        auto corrupt = whole;
        corrupt[index] = '\xff';
        check(corrupt);
    }
}

} // namespace
