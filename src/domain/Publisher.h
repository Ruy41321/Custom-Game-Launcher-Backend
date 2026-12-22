#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "common/Result.h"

namespace launcher::domain {

/// Mirrors the publisher_profiles_bio_length CHECK, and like it counts characters, not bytes: a
/// limit a person sees while typing cannot shrink because they typed an accent.
inline constexpr std::size_t MAX_BIO_LENGTH = 300;

/// What anybody may see of an account that publishes.
struct PublisherProfile {
    std::string id;
    std::string displayName;
    std::string bio;
    std::string avatarStorageKey; ///< empty when there is no picture
    /// Public products only. Drafts and unlisted ones are not counted, because a number is
    /// enough to reveal that they exist.
    int64_t gameCount{0};
    int64_t otherCount{0};

    bool hasProducts() const { return gameCount + otherCount > 0; }
};

common::VoidResult validateBio(std::string_view bio);

} // namespace launcher::domain
