#include <gtest/gtest.h>

#include <string>

#include "domain/Publisher.h"
#include "domain/ValidationRules.h"

namespace {

using launcher::domain::MAX_BIO_LENGTH;
using launcher::domain::validateBio;

std::string repeated(const std::string& text, std::size_t times) {
    std::string result;
    for (std::size_t i = 0; i < times; ++i) {
        result += text;
    }
    return result;
}

TEST(PublisherTest, ABioIsMeasuredInCharactersAndNotInBytes) {
    EXPECT_TRUE(validateBio(repeated("a", MAX_BIO_LENGTH)).ok());
    EXPECT_TRUE(validateBio(repeated("\xC3\xA8", MAX_BIO_LENGTH)).ok());

    const auto refused = validateBio(repeated("a", MAX_BIO_LENGTH + 1));
    ASSERT_FALSE(refused.ok());
    EXPECT_EQ(refused.error().rule, launcher::domain::rules::BIO_TOO_LONG);
}

TEST(PublisherTest, ABioMayHaveLinesAndNoOtherControlCharacter) {
    EXPECT_TRUE(validateBio("").ok());
    EXPECT_TRUE(validateBio("First line\nSecond line").ok());
    EXPECT_FALSE(validateBio("bell\a").ok());
}

} // namespace
