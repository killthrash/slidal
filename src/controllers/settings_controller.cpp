#include "settings_controller.h"

#include "controllers/player_controller.h"

#include <utility>

namespace slidal {

namespace {
constexpr std::string_view k_settings_nav_id = "settings";

std::string_view theme_kind_to_string(ThemeKind kind)
{
    switch (kind) {
    case ThemeKind::AmberDark: return "amber-dark";
    case ThemeKind::OceanDark: return "ocean-dark";
    case ThemeKind::CalmDark: return "calm-dark";
    case ThemeKind::NeutralDark: return "neutral-dark";
    case ThemeKind::MistLight: return "mist-light";
    }
    return "amber-dark";
}

ThemeKind string_to_theme_kind(std::string_view kind)
{
    if (kind == "ocean-dark") return ThemeKind::OceanDark;
    if (kind == "calm-dark") return ThemeKind::CalmDark;
    if (kind == "neutral-dark") return ThemeKind::NeutralDark;
    if (kind == "mist-light") return ThemeKind::MistLight;
    return ThemeKind::AmberDark;
}
}

SettingsController::SettingsController(SettingsStore &settings, PlayerController &player,
                                       slint::ComponentHandle<AppWindow> window)
    : settings_(settings), player_(player), window_(std::move(window)) {}

void SettingsController::open()
{
    window_->global<Navigation>().set_page(slint::SharedString{k_settings_nav_id});
    publish();
}

void SettingsController::set_quality(std::string_view quality)
{
    settings_.set_streaming_quality(quality);
    publish();
    player_.apply_quality_change();
}

void SettingsController::set_theme_kind(ThemeKind kind)
{
    settings_.set_theme_kind(theme_kind_to_string(kind));
}

void SettingsController::restore_theme()
{
    window_->global<Theme>().set_kind(string_to_theme_kind(settings_.get().theme_kind));
}

void SettingsController::publish()
{
    window_->global<SettingsView>().set_quality(
        slint::SharedString{settings_.get().streaming_quality});
}

} // namespace slidal
