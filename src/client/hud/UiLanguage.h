#pragma once

#include <string_view>

namespace svc::client::hud {
constexpr bool gameUsesEnglishUi(std::string_view code) {
    return !(code == "ja" || code.starts_with("ja_") || code.starts_with("ja-"));
}

// Offer the other language first, then a fixed selection matching Minecraft.
constexpr std::string_view nextUiLanguage(std::string_view current, bool gameEnglish) {
    auto fixed = gameEnglish ? "en_US" : "ja_JP";
    if (current == fixed) return "auto";
    if (current == "auto") return gameEnglish ? "ja_JP" : "en_US";
    return fixed;
}
} // namespace svc::client::hud
