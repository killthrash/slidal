#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace slidal {

struct Settings {
    std::string streaming_quality{"HI_RES_LOSSLESS"};
    int volume{70};
    std::string theme_kind{"amber-dark"};
    bool sidebar_collapsed{false};
};

class SettingsStore {
public:
    SettingsStore();

    [[nodiscard]] const Settings &get() const { return settings_; }

    void set_streaming_quality(std::string_view quality);
    void set_volume(int volume);
    void set_theme_kind(std::string_view kind);
    void set_sidebar_collapsed(bool collapsed);

private:
    void load();
    void save() const;

    Settings settings_;
    std::filesystem::path path_;
};

} // namespace slidal
