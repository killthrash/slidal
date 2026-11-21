#pragma once

#include "app-window.h"
#include "core/settings/settings_store.h"

#include <slint.h>

#include <string_view>

namespace slidal
{

class PlayerController;

class SettingsController
{
  public:
    SettingsController(SettingsStore &settings, PlayerController &player,
                       slint::ComponentHandle<AppWindow> window);

    void open();
    void set_quality(StreamingQuality quality);
    void set_video_quality(VideoQuality quality);
    void set_normalization_mode(NormalizationMode mode);
    void set_normalization_target(float target);
    void set_autoplay(bool enabled);
    void set_hardware_acceleration(bool enabled);
    void set_launch_at_login(bool enabled);
    void set_theme_kind(ThemeKind kind);
    void restore_theme();
    void clear_cover_cache();

  private:
    void publish();

    SettingsStore &settings_;
    PlayerController &player_;
    slint::ComponentHandle<AppWindow> window_;
};

} // namespace slidal
