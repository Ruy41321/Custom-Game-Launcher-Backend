#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "common/Result.h"
#include "domain/Manifest.h"

namespace launcher::domain {

/// What Android identifies an application by, as the publishing client read it from the APK.
///
/// Declared rather than extracted here: reading a binary manifest and a signing block would put
/// a second parser of hostile input in this process, for facts the phone checks against the real
/// file anyway. A publisher who lies produces a build that refuses to install, not one that
/// installs something else.
struct AndroidPackage {
    std::string packageName;
    int64_t versionCode{0};
    int32_t minSdk{0};
    int32_t targetSdk{0};
    std::string signerSha256;
};

/// An Android build that already exists for a game, with the version it belongs to.
struct AndroidRelease {
    std::string buildId;
    AndroidPackage package;
    int versionMajor{0};
    int versionMinor{0};
    int versionPatch{0};
    /// Set on a candidate that will take this build's place in the same version.
    std::string replacesBuildId{};
    /// Whether players can already have the build that is replaced.
    bool replacesPublished{false};
};

/// The largest versionCode Google Play and Android tooling accept.
inline constexpr int64_t MAX_ANDROID_VERSION_CODE = 2100000000;
inline constexpr int32_t MAX_ANDROID_SDK = 10000;
inline constexpr std::size_t MAX_PACKAGE_NAME_LENGTH = 255;

common::VoidResult validateAndroidPackage(const AndroidPackage& package);

/// An Android build is exactly one `.apk`, which is also what gets opened.
common::VoidResult validateAndroidManifest(const std::vector<ManifestEntry>& files,
                                           std::string_view entrypoint,
                                           std::string_view launchArgs);

/// Refuses a build that could not replace, or be replaced by, the ones already published.
///
/// Android updates an application only when the package and the signer match and the versionCode
/// does not go down. Found out here it is a message to the publisher; found out later it is an
/// error on every player's phone.
common::VoidResult validateAndroidUpdate(const AndroidRelease& candidate,
                                         const std::vector<AndroidRelease>& existing);

} // namespace launcher::domain
