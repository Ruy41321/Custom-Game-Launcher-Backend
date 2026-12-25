#include "domain/AndroidBuild.h"

#include <algorithm>
#include <tuple>

namespace launcher::domain {
namespace {

using common::ErrorCode;
using common::VoidResult;

VoidResult invalid(std::string detail) {
    return VoidResult::failure(ErrorCode::InvalidInput, std::move(detail));
}

bool isAsciiLetter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/// Two or more dot-separated segments, each starting with a letter. The migration's CHECK says
/// the same thing.
bool isPackageName(std::string_view name) {
    if (name.empty() || name.size() > MAX_PACKAGE_NAME_LENGTH) {
        return false;
    }
    bool atSegmentStart = true;
    int segments = 0;
    for (const char c : name) {
        if (atSegmentStart) {
            if (!isAsciiLetter(c)) {
                return false;
            }
            atSegmentStart = false;
            ++segments;
        } else if (c == '.') {
            atSegmentStart = true;
        } else if (!isAsciiLetter(c) && !(c >= '0' && c <= '9') && c != '_') {
            return false;
        }
    }
    return !atSegmentStart && segments >= 2;
}

bool endsWithApk(std::string_view path) {
    constexpr std::string_view EXTENSION = ".apk";
    if (path.size() <= EXTENSION.size()) {
        return false;
    }
    const auto tail = path.substr(path.size() - EXTENSION.size());
    return std::equal(tail.begin(), tail.end(), EXTENSION.begin(), [](char a, char b) {
        return (a >= 'A' && a <= 'Z' ? static_cast<char>(a - 'A' + 'a') : a) == b;
    });
}

std::string describe(const AndroidRelease& release) {
    return std::to_string(release.versionMajor) + "." + std::to_string(release.versionMinor) + "." +
           std::to_string(release.versionPatch) + " (versionCode " +
           std::to_string(release.package.versionCode) + ")";
}

} // namespace

VoidResult validateAndroidPackage(const AndroidPackage& package) {
    if (!isPackageName(package.packageName)) {
        return invalid("android.packageName is not a valid application id");
    }
    if (package.versionCode < 1 || package.versionCode > MAX_ANDROID_VERSION_CODE) {
        return invalid("android.versionCode must be between 1 and " +
                       std::to_string(MAX_ANDROID_VERSION_CODE));
    }
    if (package.minSdk < 1 || package.targetSdk < package.minSdk ||
        package.targetSdk > MAX_ANDROID_SDK) {
        return invalid("android.minSdk must be at least 1 and no greater than android.targetSdk");
    }
    if (!isSha256Hex(package.signerSha256)) {
        return invalid("android.signerSha256 must be 64 lowercase hex characters");
    }
    return VoidResult::success();
}

VoidResult validateAndroidManifest(const std::vector<ManifestEntry>& files,
                                   std::string_view entrypoint,
                                   std::string_view launchArgs) {
    if (files.size() != 1 || files.front().relativePath != entrypoint || !endsWithApk(entrypoint)) {
        return invalid("an android build is exactly one .apk file, which is also its entrypoint");
    }
    if (!launchArgs.empty()) {
        return invalid("an android build cannot carry launchArgs");
    }
    return VoidResult::success();
}

VoidResult validateAndroidUpdate(const AndroidRelease& candidate,
                                 const std::vector<AndroidRelease>& existing) {
    const auto versionOf = [](const AndroidRelease& release) {
        return std::tie(release.versionMajor, release.versionMinor, release.versionPatch);
    };

    for (const auto& other : existing) {
        if (other.buildId == candidate.buildId) {
            continue;
        }
        if (other.package.packageName != candidate.package.packageName) {
            return VoidResult::failure(ErrorCode::Conflict,
                                       "this game's android builds use the package " +
                                           other.package.packageName);
        }
        if (other.package.signerSha256 != candidate.package.signerSha256) {
            return VoidResult::failure(ErrorCode::Conflict,
                                       "this APK is signed with a different key from version " +
                                           describe(other));
        }

        if (other.buildId == candidate.replacesBuildId) {
            // A phone that has the replaced build compares versionCode and nothing else: with the
            // same one it would keep what it has, and with a lower one it would refuse.
            if (candidate.replacesPublished &&
                candidate.package.versionCode <= other.package.versionCode) {
                return VoidResult::failure(ErrorCode::Conflict,
                                           "android.versionCode must be greater than that of the "
                                           "published build it replaces, version " +
                                               describe(other));
            }
            continue;
        }

        const bool isNewer = versionOf(candidate) > versionOf(other);
        const bool ordered = isNewer ? candidate.package.versionCode > other.package.versionCode
                                     : candidate.package.versionCode < other.package.versionCode;
        if (!ordered) {
            return VoidResult::failure(ErrorCode::Conflict,
                                       "android.versionCode must be " +
                                           std::string(isNewer ? "greater" : "lower") +
                                           " than that of version " + describe(other));
        }
    }
    return VoidResult::success();
}

} // namespace launcher::domain
