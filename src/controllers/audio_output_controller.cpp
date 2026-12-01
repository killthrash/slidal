#include "audio_output_controller.h"

#include <algorithm>
#include <utility>

namespace slidal
{

AudioOutputController::AudioOutputController(const AudioOutputView &view, audio::AudioEngine &engine,
                                             SettingsStore &settings)
    : view_(view), engine_(engine), settings_(settings)
{
    view_.on_refresh([this] { engine_.refresh_outputs(); });
    view_.on_select([this](slint::SharedString key) {
        if (view_.get_switching() || view_.get_loading() || !engine_.ready())
            return;
        view_.set_selection_failed(false);
        view_.set_switching(true);
        engine_.select_output(std::string{key});
    });

    if (engine_.ready()) {
        engine_.set_on_outputs_changed([this, lifetime = std::weak_ptr{lifetime_}](audio::AudioEngine::Outputs outputs) {
            if (lifetime.lock())
                update(std::move(outputs));
        });
        engine_.refresh_outputs();
    } else {
        view_.set_loading(false);
        view_.set_enumeration_failed(true);
    }
}

void AudioOutputController::update(audio::AudioEngine::Outputs outputs)
{
    const auto active = std::ranges::find_if(outputs.devices, [&](const auto &device) {
        return outputs.active_key.empty() ? device.is_default : device.key == outputs.active_key;
    });
    view_.set_active_name(active == outputs.devices.end() ? slint::SharedString{} : slint::SharedString{active->name});
    view_.set_active_key(slint::SharedString{outputs.active_key});
    view_.set_fallback(!outputs.preferred_key.empty() && outputs.active_key.empty());
    view_.set_loading(false);
    view_.set_enumeration_failed(outputs.enumeration_failed);
    if (outputs.selection_finished) {
        if (!outputs.selection_failed)
            settings_.set_audio_output(outputs.preferred_key);
        view_.set_selection_failed(outputs.selection_failed);
        view_.set_switching(false);
    }

    if (devices_ != outputs.devices) {
        devices_ = std::move(outputs.devices);
        std::vector<AudioOutputRow> rows;
        rows.reserve(devices_.size());
        for (const auto &device : devices_)
            rows.push_back({slint::SharedString{device.key}, slint::SharedString{device.name}});
        view_.set_devices(std::make_shared<slint::VectorModel<AudioOutputRow>>(std::move(rows)));
    }
}

}
