#pragma once

#include <array>
#include <string_view>

namespace slidal
{

struct LanguageOption {
    std::string_view id;
    std::string_view name;
    std::string_view tidal_locale;
};

inline constexpr std::array k_languages{
    LanguageOption{"en", "English", "en-US"},
    LanguageOption{"pl", "Polski", "pl-PL"},
};

[[nodiscard]] constexpr int language_index(std::string_view id)
{
    for (int index = 0; index < static_cast<int>(k_languages.size()); ++index) {
        if (k_languages[index].id == id)
            return index;
    }
    return 0;
}

} // namespace slidal
