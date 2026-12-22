#pragma once

#include <filesystem>

namespace launcher::storage {

/// Whether a file is a ZIP archive whose directory lists `AndroidManifest.xml`.
///
/// A sanity check, not a verification: it stops a renamed zip or a desktop executable from being
/// published as an Android build. Every length is bounded by the file's own size and nothing is
/// decompressed, so a hostile archive costs a bounded read and a "no".
bool looksLikeApk(const std::filesystem::path& path);

} // namespace launcher::storage
