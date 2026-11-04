#pragma once

#include "core/tidal/playback.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace slidal {

enum class ThemeId { amber_dark, ocean_dark, calm_dark, neutral_dark, mist_light };

enum class VideoQualityTier { best, medium, data_saver };

struct Settings {
    tidal::StreamingQuality streaming_quality{tidal::StreamingQuality::hi_res_lossless};
    VideoQualityTier video_quality{VideoQualityTier::best};
    int volume{70};
    ThemeId theme_kind{ThemeId::amber_dark};
    bool sidebar_collapsed{false};
};

class SettingsStore {
public:
    SettingsStore();

    [[nodiscard]] const Settings &get() const { return settings_; }

    void set_streaming_quality(tidal::StreamingQuality quality);
    void set_video_quality(VideoQualityTier quality);
    void set_volume(int volume);
    void set_theme_kind(ThemeId kind);
    void set_sidebar_collapsed(bool collapsed);

private:
    void load();
    void save() const;

    Settings settings_;
    std::filesystem::path path_;
};

} // namespace slidal
