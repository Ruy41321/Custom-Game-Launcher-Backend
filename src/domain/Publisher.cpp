#include "domain/Publisher.h"

#include <algorithm>

#include "domain/ValidationRules.h"

namespace launcher::domain {

common::VoidResult validateBio(std::string_view bio) {
    // Every UTF-8 character has exactly one byte that is not a continuation byte.
    const auto length = std::count_if(bio.begin(), bio.end(), [](char character) {
        return (static_cast<unsigned char>(character) & 0xC0U) != 0x80U;
    });
    if (static_cast<std::size_t>(length) > MAX_BIO_LENGTH) {
        return common::VoidResult::failure(common::invalidInput(
            "bio must be at most " + std::to_string(MAX_BIO_LENGTH) + " characters",
            rules::BIO_TOO_LONG,
            {std::to_string(MAX_BIO_LENGTH)}));
    }

    const bool clean = std::none_of(bio.begin(), bio.end(), [](char character) {
        return static_cast<unsigned char>(character) < 0x20 && character != '\n';
    });
    if (!clean) {
        return common::VoidResult::failure(
            common::invalidInput("bio must not contain control characters", rules::BIO_INVALID));
    }
    return common::VoidResult::success();
}

} // namespace launcher::domain
