#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/Result.h"

namespace launcher::domain {

/// Mirrors the games_tags_count CHECK of migration 0011.
inline constexpr std::size_t MAX_TAGS_PER_GAME = 10;

/// Every tag a publisher may choose, in the order a client shows them.
///
/// A fixed list and not free text, because a filter only works when two publishers mean the same
/// thing by the same word. The names are the wire contract and a client translates them, so one
/// may be added and none may be renamed.
std::span<const std::string_view> gameTags();

bool isGameTag(std::string_view tag);

/// Refuses an unknown tag and more than MAX_TAGS_PER_GAME. Repeats are dropped first, and the
/// publisher's order is kept.
common::Result<std::vector<std::string>> validateGameTags(std::vector<std::string> tags);

} // namespace launcher::domain
