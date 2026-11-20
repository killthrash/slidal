#include "settings_controller.h"

#include "controllers/player_controller.h"
#include "core/autostart.h"

#include <algorithm>
#include <format>
#include <utility>

namespace slidal {

namespace {

tidal::StreamingQuality to_core_quality(StreamingQuality quality)
{
    switch (quality) {
    case StreamingQuality::Low: return tidal::StreamingQuality::low;
    case StreamingQuality::High: return tidal::StreamingQuality::high;
    case StreamingQuality::Lossless: return tidal::StreamingQuality::lossless;
    case StreamingQuality::HiResLossless: return tidal::StreamingQuality::hi_res_lossless;
    }
    return tidal::StreamingQuality::hi_res_lossless;
}

StreamingQuality to_ui_quality(tidal::StreamingQuality quality)
{
    switch (quality) {
    case tidal::StreamingQuality::low: return StreamingQuality::Low;
    case tidal::StreamingQuality::high: return StreamingQuality::High;
    case tidal::StreamingQuality::lossless: return StreamingQuality::Lossless;
    case tidal::StreamingQuality::hi_res_lossless: return StreamingQuality::HiResLossless;
    }
    return StreamingQuality::HiResLossless;
}

VideoQualityTier to_core_video_quality(VideoQuality quality)
{
    switch (quality) {
    case VideoQuality::Best: return VideoQualityTier::best;
    case VideoQuality::Medium: return VideoQualityTier::medium;
    case VideoQuality::DataSaver: return VideoQualityTier::data_saver;
    }
    return VideoQualityTier::best;
}

VideoQuality to_ui_video_quality(VideoQualityTier quality)
{
    switch (quality) {
    case VideoQualityTier::best: return VideoQuality::Best;
    case VideoQualityTier::medium: return VideoQuality::Medium;
    case VideoQualityTier::data_saver: return VideoQuality::DataSaver;
    }
    return VideoQuality::Best;
}

LoudnessMode to_core_normalization_mode(NormalizationMode mode)
{
    switch (mode) {
    case NormalizationMode::Off: return LoudnessMode::off;
    case NormalizationMode::Track: return LoudnessMode::track;
    case NormalizationMode::Album: return LoudnessMode::album;
    }
    return LoudnessMode::album;
}

NormalizationMode to_ui_normalization_mode(LoudnessMode mode)
{
    switch (mode) {
    case LoudnessMode::off: return NormalizationMode::Off;
    case LoudnessMode::track: return NormalizationMode::Track;
    case LoudnessMode::album: return NormalizationMode::Album;
    }
    return NormalizationMode::Album;
}

ThemeId to_theme_id(ThemeKind kind)
{
    switch (kind) {
    case ThemeKind::AmberDark: return ThemeId::amber_dark;
    case ThemeKind::OceanDark: return ThemeId::ocean_dark;
    case ThemeKind::CalmDark: return ThemeId::calm_dark;
    case ThemeKind::NeutralDark: return ThemeId::neutral_dark;
    case ThemeKind::MistLight: return ThemeId::mist_light;
    }
    return ThemeId::amber_dark;
}

ThemeKind to_theme_kind(ThemeId id)
{
    switch (id) {
    case ThemeId::amber_dark: return ThemeKind::AmberDark;
    case ThemeId::ocean_dark: return ThemeKind::OceanDark;
    case ThemeId::calm_dark: return ThemeKind::CalmDark;
    case ThemeId::neutral_dark: return ThemeKind::NeutralDark;
    case ThemeId::mist_light: return ThemeKind::MistLight;
    }
    return ThemeKind::AmberDark;
}
}

SettingsController::SettingsController(SettingsStore &settings, PlayerController &player,
                                       slint::ComponentHandle<AppWindow> window)
    : settings_(settings), player_(player), window_(std::move(window)) {}

void SettingsController::open()
{
    window_->global<Navigation>().set_page(NavPage::Settings);
    publish();
}

void SettingsController::set_quality(StreamingQuality quality)
{
    settings_.set_streaming_quality(to_core_quality(quality));
    publish();
    player_.apply_quality_change();
}

void SettingsController::set_video_quality(VideoQuality quality)
{
    settings_.set_video_quality(to_core_video_quality(quality));
    publish();
}

void SettingsController::set_theme_kind(ThemeKind kind)
{
    settings_.set_theme_kind(to_theme_id(kind));
}

void SettingsController::set_autoplay(bool enabled)
{
    settings_.set_autoplay(enabled);
    publish();
}

void SettingsController::set_hardware_acceleration(bool enabled)
{
    settings_.set_hardware_acceleration(enabled);
    window_->global<SettingsView>().set_hardware_acceleration(settings_.get().hardware_acceleration);
}

void SettingsController::set_launch_at_login(bool enabled)
{
    autostart::set_enabled(enabled);
    publish();
}

void SettingsController::set_normalization_mode(NormalizationMode mode)
{
    settings_.set_normalization_mode(to_core_normalization_mode(mode));
    publish();
    player_.apply_normalization_change(settings_.get().normalization_target);
}

void SettingsController::set_normalization_target(float target)
{
    settings_.set_normalization_target(std::clamp(target, -24.0f, -10.0f));
    player_.apply_normalization_change(settings_.get().normalization_target);
}

void SettingsController::restore_theme()
{
    window_->global<Theme>().set_kind(to_theme_kind(settings_.get().theme_kind));
}

void SettingsController::clear_cover_cache()
{
    const CoverCacheSummary summary = slidal::clear_cover_cache();
    if (summary.files == 0) {
        window_->global<Notifier>().invoke_show(
            slint::SharedString{"Cover cache is already empty"});
        return;
    }
    const double megabytes = static_cast<double>(summary.bytes) / (1024.0 * 1024.0);
    window_->global<Notifier>().invoke_show(slint::SharedString{
        std::format("Cleared {} cover{} · {:.1f} MB", summary.files,
                    summary.files == 1 ? "" : "s", megabytes)});
}

void SettingsController::publish()
{
    window_->global<SettingsView>().set_quality(
        to_ui_quality(settings_.get().streaming_quality));
    window_->global<SettingsView>().set_video_quality(
        to_ui_video_quality(settings_.get().video_quality));
    window_->global<SettingsView>().set_normalization_mode(
        to_ui_normalization_mode(settings_.get().normalization_mode));
    window_->global<SettingsView>().set_normalization_target(
        settings_.get().normalization_target);
    window_->global<SettingsView>().set_autoplay(settings_.get().autoplay);
    window_->global<SettingsView>().set_hardware_acceleration(settings_.get().hardware_acceleration);
    window_->global<SettingsView>().set_launch_at_login(autostart::enabled());
}

} // namespace slidal
