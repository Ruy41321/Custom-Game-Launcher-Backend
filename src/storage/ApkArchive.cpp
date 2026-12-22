#include "storage/ApkArchive.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>

namespace launcher::storage {
namespace {

constexpr std::string_view LOCAL_HEADER{"PK\x03\x04", 4};
constexpr std::string_view CENTRAL_HEADER{"PK\x01\x02", 4};
constexpr std::string_view END_OF_DIRECTORY{"PK\x05\x06", 4};
constexpr std::string_view MANIFEST = "AndroidManifest.xml";

constexpr std::size_t END_RECORD_BYTES = 22;
constexpr std::size_t CENTRAL_RECORD_BYTES = 46;
constexpr std::uint64_t MAX_COMMENT_BYTES = 65535;
/// Far beyond any real application, and small enough to read into memory.
constexpr std::uint64_t MAX_DIRECTORY_BYTES = 64ULL * 1024 * 1024;

std::uint32_t littleEndian(std::string_view bytes, std::size_t offset, std::size_t width) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < width; ++i) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + i]))
                 << (8 * i);
    }
    return value;
}

bool readAt(std::ifstream& file, std::uint64_t offset, std::uint64_t length, std::string& into) {
    into.resize(static_cast<std::size_t>(length));
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(into.data(), static_cast<std::streamsize>(length));
    return static_cast<std::uint64_t>(file.gcount()) == length;
}

} // namespace

bool looksLikeApk(const std::filesystem::path& path) {
    std::error_code error;
    const std::uint64_t size = std::filesystem::file_size(path, error);
    if (error || size < LOCAL_HEADER.size() + END_RECORD_BYTES) {
        return false;
    }

    std::ifstream file(path, std::ios::binary);
    std::string bytes;
    if (!file || !readAt(file, 0, LOCAL_HEADER.size(), bytes) || bytes != LOCAL_HEADER) {
        return false;
    }

    const std::uint64_t tailLength = std::min(size, MAX_COMMENT_BYTES + END_RECORD_BYTES);
    if (!readAt(file, size - tailLength, tailLength, bytes)) {
        return false;
    }
    const auto end = bytes.rfind(END_OF_DIRECTORY);
    if (end == std::string::npos || bytes.size() - end < END_RECORD_BYTES) {
        return false;
    }

    const std::uint64_t directoryLength = littleEndian(bytes, end + 12, 4);
    const std::uint64_t directoryOffset = littleEndian(bytes, end + 16, 4);
    if (directoryLength > MAX_DIRECTORY_BYTES || directoryOffset + directoryLength > size ||
        !readAt(file, directoryOffset, directoryLength, bytes)) {
        return false;
    }

    const std::string_view directory = bytes;
    std::size_t position = 0;
    while (directory.size() - position >= CENTRAL_RECORD_BYTES &&
           directory.substr(position, CENTRAL_HEADER.size()) == CENTRAL_HEADER) {
        const std::size_t nameLength = littleEndian(directory, position + 28, 2);
        const std::size_t extraLength = littleEndian(directory, position + 30, 2);
        const std::size_t commentLength = littleEndian(directory, position + 32, 2);

        if (directory.substr(position + CENTRAL_RECORD_BYTES, nameLength) == MANIFEST) {
            return true;
        }

        const std::size_t next =
            position + CENTRAL_RECORD_BYTES + nameLength + extraLength + commentLength;
        if (next > directory.size()) {
            return false;
        }
        position = next;
    }
    return false;
}

} // namespace launcher::storage
