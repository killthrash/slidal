#include "settings_store.h"

#include "core/tidal/json.h"

#include <simdjson.h>

#include <shlobj.h>

#include <array>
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

std::filesystem::path app_settings_path()
{
    PWSTR raw{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &raw)) || !raw)
        return {};
    std::filesystem::path dir{raw};
    CoTaskMemFree(raw);
    dir /= "slidal";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir / "settings.json";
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

SettingsStore::SettingsStore() : path_(app_settings_path()) { load(); }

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
}

void SettingsStore::save() const
{
    if (path_.empty())
        return;

    const std::filesystem::path tmp = path_.string() + ".tmp";
    {
        std::ofstream stream(tmp, std::ios::binary | std::ios::trunc);
        if (!stream)
            return;
        stream << "{\"version\":\"" << k_version
               << "\",\"streaming_quality\":\"" << settings_.streaming_quality
               << "\"}";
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

} // namespace slidal
