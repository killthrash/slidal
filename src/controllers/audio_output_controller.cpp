#include "audio_output_controller.h"

#include <algorithm>
#include <utility>

namespace slidal
{

AudioOutputController::AudioOutputController(const AudioOutputView &view, audio::AudioEngine &engine,
                                             SettingsStore &settings, std::function<void()> renegotiate)
    : view_(view), engine_(engine), settings_(settings), renegotiate_(std::move(renegotiate))
{
    view_.set_bit_perfect(settings_.get().bit_perfect);
    view_.set_bit_perfect_strict(settings_.get().bit_perfect_strict);
    view_.on_set_bit_perfect([this](bool enabled, bool strict) {
        const auto &saved = settings_.get();
        if (enabled && (view_.get_switching() || view_.get_active_key().empty()))
            return;
        const bool renegotiate = enabled ? !saved.bit_perfect || (strict && !saved.bit_perfect_strict)
            : saved.bit_perfect && view_.get_playback_blocked() && !view_.get_switching();
        engine_.set_direct_output(enabled, strict);
        settings_.set_bit_perfect(enabled, strict);
        view_.set_bit_perfect(enabled);
        view_.set_bit_perfect_strict(strict);
        if (renegotiate)
            renegotiate_();
    });
    if (settings_.get().audio_output.empty() && (settings_.get().bit_perfect || settings_.get().bit_perfect_strict))
        view_.invoke_set_bit_perfect(false, false);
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
    using Status = audio::AudioEngine::DirectStatus;
    auto status = DirectOutputStatus::Idle;
    switch (outputs.direct_status) {
        case Status::idle: break;
        case Status::active: status = DirectOutputStatus::Active; break;
        case Status::incompatible: status = DirectOutputStatus::Incompatible; break;
        case Status::unavailable: status = DirectOutputStatus::Unavailable; break;
        case Status::volume_changed: status = DirectOutputStatus::VolumeChanged; break;
    }
    view_.set_direct_status(status);
    view_.set_direct_bits(static_cast<int>(outputs.direct_bits));
    view_.set_direct_rate(static_cast<int>(outputs.direct_rate));
    view_.set_processed_fallback(outputs.processed_fallback);
    const auto active = std::ranges::find_if(outputs.devices, [&](const auto &device) {
        return outputs.active_key.empty() ? device.is_default : device.key == outputs.active_key;
    });
    view_.set_active_name(active == outputs.devices.end() ? slint::SharedString{} : slint::SharedString{active->name});
    view_.set_active_key(slint::SharedString{outputs.active_key});
    view_.set_fallback(!outputs.preferred_key.empty() && outputs.active_key.empty());
    view_.set_loading(false);
    view_.set_enumeration_failed(outputs.enumeration_failed);
    if (outputs.selection_finished) {
        if (!outputs.selection_failed) {
            if (outputs.preferred_key.empty() && (settings_.get().bit_perfect || settings_.get().bit_perfect_strict))
                view_.invoke_set_bit_perfect(false, false);
            settings_.set_audio_output(outputs.preferred_key);
        }
        view_.set_selection_failed(outputs.selection_failed);
        view_.set_switching(false);
        if (outputs.renegotiate)
            renegotiate_();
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
