#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace launcher::testing {

/// The smallest thing the server accepts as an APK: a ZIP with one stored, empty entry. `salt`
/// goes in the archive comment, so two builds in a test can differ in content.
inline std::string sampleApk(std::string_view salt = {},
                             std::string_view entry = "AndroidManifest.xml") {
    const auto number = [](std::uint32_t value, int width) {
        std::string bytes;
        for (int i = 0; i < width; ++i) {
            bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
        }
        return bytes;
    };
    const auto nameLength = number(static_cast<std::uint32_t>(entry.size()), 2);

    std::string file = std::string("PK\x03\x04", 4) + number(20, 2) + std::string(20, '\0') +
                       nameLength + number(0, 2) + std::string(entry);
    const auto directoryOffset = static_cast<std::uint32_t>(file.size());

    const std::string directory = std::string("PK\x01\x02", 4) + number(20, 2) + number(20, 2) +
                                  std::string(20, '\0') + nameLength + std::string(16, '\0') +
                                  std::string(entry);
    file += directory;
    file += std::string("PK\x05\x06", 4) + number(0, 4) + number(1, 2) + number(1, 2) +
            number(static_cast<std::uint32_t>(directory.size()), 4) + number(directoryOffset, 4) +
            number(static_cast<std::uint32_t>(salt.size()), 2) + std::string(salt);
    return file;
}

} // namespace launcher::testing
