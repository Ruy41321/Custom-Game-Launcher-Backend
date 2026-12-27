#include "domain/GameTag.h"

#include <algorithm>
#include <array>
#include <utility>

namespace launcher::domain {
namespace {

using common::ErrorCode;
using Tags = common::Result<std::vector<std::string>>;

constexpr auto GAME_TAGS = std::to_array<std::string_view>({
    // What you do
    "action",
    "adventure",
    "rpg",
    "strategy",
    "simulation",
    "puzzle",
    "platformer",
    "shooter",
    "fighting",
    "racing",
    "sports",
    "survival",
    "horror",
    "arcade",
    "casual",
    "party",
    "music",
    "card",
    "board",
    "educational",
    // More precisely
    "first-person-shooter",
    "hack-and-slash",
    "stealth",
    "roguelike",
    "metroidvania",
    "souls-like",
    "tower-defense",
    "turn-based",
    "real-time-strategy",
    "battle-royale",
    "moba",
    "mmo",
    "sandbox",
    "open-world",
    "building",
    "crafting",
    "exploration",
    "management",
    "idle",
    "visual-novel",
    "point-and-click",
    "story-rich",
    "physics",
    // With whom
    "singleplayer",
    "multiplayer",
    "co-op",
    "local-multiplayer",
    "competitive",
    // How it looks and where it is set
    "2d",
    "3d",
    "pixel-art",
    "retro",
    "anime",
    "fantasy",
    "medieval",
    "mythology",
    "sci-fi",
    "space",
    "zombies",
    "vr",
    // How it feels
    "relaxing",
    "difficult",
    "funny",
    "family",
});

} // namespace

std::span<const std::string_view> gameTags() {
    return GAME_TAGS;
}

bool isGameTag(std::string_view tag) {
    return std::ranges::find(GAME_TAGS, tag) != GAME_TAGS.end();
}

Tags validateGameTags(std::vector<std::string> tags) {
    std::vector<std::string> kept;
    for (auto& tag : tags) {
        if (!isGameTag(tag)) {
            return Tags::failure(ErrorCode::InvalidInput,
                                 "tags must be names listed under catalog.tags in /capabilities");
        }
        if (std::ranges::find(kept, tag) == kept.end()) {
            kept.push_back(std::move(tag));
        }
    }
    if (kept.size() > MAX_TAGS_PER_GAME) {
        return Tags::failure(ErrorCode::InvalidInput,
                             "a game may have at most " + std::to_string(MAX_TAGS_PER_GAME) +
                                 " tags");
    }
    return Tags::success(std::move(kept));
}

} // namespace launcher::domain
