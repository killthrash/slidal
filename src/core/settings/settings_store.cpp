#include "settings_store.h"

#include "core/app_paths.h"
#include "core/tidal/json.h"

#include <simdjson.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace slidal {

namespace {

constexpr std::string_view k_version = "1";

bool is_valid_quality(std::string_view quality)
{
    constexpr std::array valid{
        std::string_view{"LOW"},
        std::string_view{"HIGH"},
        std::string_view{"LOSSLESS"},
        std::string_view{"HI_RES_LOSSLESS"},
    };
    for (const auto candidate : valid)
        if (quality == candidate)
            return true;
    return false;
}

bool is_valid_theme_kind(std::string_view kind)
{
    constexpr std::array valid{
        std::string_view{"amber-dark"},
        std::string_view{"ocean-dark"},
        std::string_view{"calm-dark"},
        std::string_view{"neutral-dark"},
        std::string_view{"mist-light"},
    };
    for (const auto candidate : valid)
        if (kind == candidate)
            return true;
    return false;
}

std::string read_file(const std::filesystem::path &path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        return {};
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

} // namespace

SettingsStore::SettingsStore() : path_(settings_file())
{
    if (path_.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(path_.parent_path(), ec);
    load();
}

void SettingsStore::load()
{
    if (path_.empty())
        return;

    const std::string body = read_file(path_);
    if (body.empty())
        return;

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    if (parser.parse(body).get(root) != simdjson::SUCCESS)
        return;

    const auto quality = tidal::json::str(root, "streaming_quality");
    if (is_valid_quality(quality))
        settings_.streaming_quality = quality;

    const auto volume = tidal::json::integer(root, "volume", -1);
    if (volume >= 0 && volume <= 100)
        settings_.volume = static_cast<int>(volume);

    const auto theme_kind = tidal::json::str(root, "theme_kind");
    if (is_valid_theme_kind(theme_kind))
        settings_.theme_kind = theme_kind;

    const auto sidebar_collapsed = tidal::json::integer(root, "sidebar_collapsed", -1);
    if (sidebar_collapsed >= 0)
        settings_.sidebar_collapsed = sidebar_collapsed != 0;
}

void SettingsStore::save() const
{
    if (path_.empty())
        return;

    const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
        w.kv("version", k_version);
        w.kv("streaming_quality", settings_.streaming_quality);
        w.kv("volume", settings_.volume);
        w.kv("theme_kind", settings_.theme_kind);
        w.kv("sidebar_collapsed", settings_.sidebar_collapsed ? 1 : 0);
    });

    const std::filesystem::path tmp = path_.string() + ".tmp";
    {
        std::ofstream stream(tmp, std::ios::binary | std::ios::trunc);
        if (!stream)
            return;
        stream.write(body.data(), static_cast<std::streamsize>(body.size()));
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path_, ec);
    if (ec)
        std::filesystem::remove(tmp, ec);
}

void SettingsStore::set_streaming_quality(std::string_view quality)
{
    if (!is_valid_quality(quality) || quality == settings_.streaming_quality)
        return;
    settings_.streaming_quality = std::string{quality};
    save();
}

void SettingsStore::set_volume(int volume)
{
    if (volume < 0 || volume > 100 || volume == settings_.volume)
        return;
    settings_.volume = volume;
    save();
}

void SettingsStore::set_theme_kind(std::string_view kind)
{
    if (!is_valid_theme_kind(kind) || kind == settings_.theme_kind)
        return;
    settings_.theme_kind = std::string{kind};
    save();
}

void SettingsStore::set_sidebar_collapsed(bool collapsed)
{
    if (collapsed == settings_.sidebar_collapsed)
        return;
    settings_.sidebar_collapsed = collapsed;
    save();
}

} // namespace slidal
