#include "settings_controller.h"

#include "controllers/player_controller.h"

#include <utility>

namespace slidal {

namespace {
constexpr std::string_view k_settings_nav_id = "settings";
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

void SettingsController::publish()
{
    window_->global<SettingsView>().set_quality(
        slint::SharedString{settings_.get().streaming_quality});
}

} // namespace slidal
