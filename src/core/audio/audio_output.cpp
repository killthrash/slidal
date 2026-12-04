#include "audio_engine.h"

#include <algorithm>
#include <utility>
#include <string_view>

namespace slidal::audio
{

namespace
{

template <typename Char, std::size_t Size>
auto endpoint_bytes(const Char (&id)[Size])
{
    const auto end = std::find(std::begin(id), std::end(id), Char{});
    return std::as_bytes(std::span{id, end});
}

std::string endpoint_key(ma_backend backend, const ma_device_id &id)
{
    std::span<const std::byte> bytes;
    switch (backend) {
    case ma_backend_wasapi:
        bytes = endpoint_bytes(id.wasapi);
        break;
    case ma_backend_dsound:
        bytes = std::as_bytes(std::span{id.dsound});
        break;
    case ma_backend_winmm:
        bytes = std::as_bytes(std::span{&id.winmm, 1});
        break;
    case ma_backend_pulseaudio:
        bytes = endpoint_bytes(id.pulse);
        break;
    case ma_backend_alsa:
        bytes = endpoint_bytes(id.alsa);
        break;
    case ma_backend_oss:
        bytes = endpoint_bytes(id.oss);
        break;
    case ma_backend_sndio:
        bytes = endpoint_bytes(id.sndio);
        break;
    default:
        return {};
    }

    if (bytes.empty())
        return {};
    std::string key = ma_get_backend_name(backend);
    key += ':';
    constexpr char digits[] = "0123456789abcdef";
    for (const auto byte : bytes) {
        const auto value = std::to_integer<unsigned>(byte);
        key += digits[value >> 4];
        key += digits[value & 15];
    }
    return key;
}

}

ma_context *AudioEngine::context_for_output()
{
    if (active_output_ && preferred_output_.starts_with(std::string(ma_get_backend_name(ma_backend_alsa)) + ":") && alsa_context_ready_)
        return &alsa_context_;
    return ensure_audio_context() ? &audio_context_ : nullptr;
}

void AudioEngine::set_direct_output(bool enabled, bool strict)
{
    {
        std::lock_guard lock(command_mutex_);
        if (stopped_)
            return;
        Command command{Command::Kind::set_direct_output};
        command.direct_enabled = enabled;
        command.direct_strict = strict;
        commands_.push_back(std::move(command));
    }
    command_cv_.notify_one();
}

void AudioEngine::set_direct_status(DirectStatus status, unsigned bits)
{
    if (direct_status_ == status && direct_bits_ == bits)
        return;
    direct_status_ = status;
    direct_bits_ = bits;
    direct_active_.store(status == DirectStatus::active);
    publish_outputs();
}

bool AudioEngine::ensure_audio_context()
{
    if (!audio_context_ready_)
        audio_context_ready_ = ma_context_init(nullptr, 0, nullptr, &audio_context_) == MA_SUCCESS;
    return audio_context_ready_;
}

void AudioEngine::set_on_outputs_changed(std::function<void(Outputs)> callback)
{
    std::lock_guard lock(command_mutex_);
    on_outputs_changed_ = std::move(callback);
}

void AudioEngine::refresh_outputs(bool default_changed)
{
    {
        std::lock_guard lock(command_mutex_);
        if (stopped_)
            return;
        if (!commands_.empty() && commands_.back().kind == Command::Kind::refresh_outputs) {
            commands_.back().default_changed |= default_changed;
        } else {
            Command command{Command::Kind::refresh_outputs};
            command.default_changed = default_changed;
            commands_.push_back(std::move(command));
        }
    }
    command_cv_.notify_one();
}

void AudioEngine::select_output(std::string key)
{
    {
        std::lock_guard lock(command_mutex_);
        if (stopped_)
            return;
        Command command{Command::Kind::select_output};
        command.output_key = std::move(key);
        commands_.push_back(std::move(command));
    }
    command_cv_.notify_one();
}

bool AudioEngine::enumerate_outputs()
{
    ma_device_info *devices = nullptr;
    ma_uint32 count = 0;
    output_enumeration_failed_ = !ensure_audio_context() ||
        ma_context_get_devices(&audio_context_, &devices, &count, nullptr, nullptr) != MA_SUCCESS;
    if (output_enumeration_failed_)
        return false;

    output_endpoints_.clear();
    for (ma_uint32 i = 0; i < count; ++i) {
        const auto &device = devices[i];
        auto key = endpoint_key(audio_context_.backend, device.id);
        if (!key.empty() && std::ranges::none_of(output_endpoints_, [&](const auto &existing) {
                return existing.device.key == key;
            })) {
            output_endpoints_.push_back({{std::move(key), device.name, device.isDefault != 0}, device.id});
        }
    }
#ifdef __linux__
    {
        const ma_backend backend = ma_backend_alsa;
        if (!alsa_context_ready_) {
            auto config = ma_context_config_init();
            config.alsa.useVerboseDeviceEnumeration = MA_TRUE;
            alsa_context_ready_ = ma_context_init(&backend, 1, &config, &alsa_context_) == MA_SUCCESS;
        }
        if (alsa_context_ready_ &&
            ma_context_get_devices(&alsa_context_, &devices, &count, nullptr, nullptr) == MA_SUCCESS) {
            for (ma_uint32 i = 0; i < count; ++i) {
                const auto &device = devices[i];
                if (!std::string_view(device.id.alsa).starts_with("hw:"))
                    continue;
                auto key = endpoint_key(backend, device.id);
                if (std::ranges::none_of(output_endpoints_, [&](const auto &existing) {
                        return existing.device.key == key;
                    })) {
                    output_endpoints_.push_back({{std::move(key), std::string(device.name) + " (ALSA)", false},
                                                 device.id});
                }
            }
        }
    }
#endif
    return true;
}

void AudioEngine::update_outputs(bool default_changed)
{
    if (enumerate_outputs()) {
        if (opened_output_) {
            const auto opened_key = endpoint_key(opened_backend_, *opened_output_);
            if (!opened_key.empty() && std::ranges::none_of(output_endpoints_, [&](const auto &candidate) {
                    return candidate.device.key == opened_key;
                })) {
                if (state() == State::playing && !direct_output_enabled())
                    state_.store(State::paused, std::memory_order_relaxed);
                close_device();
                if (direct_output_enabled())
                    set_direct_status(DirectStatus::unavailable);
            }
        }
        const auto endpoint = std::ranges::find_if(output_endpoints_, [&](const auto &candidate) {
            return candidate.device.key == preferred_output_;
        });
        if (resolve_preferred_output_ || (!active_output_ && direct_output_enabled())) {
            resolve_preferred_output_ = false;
            if (endpoint != output_endpoints_.end())
                active_output_ = endpoint->id;
        } else if (active_output_ && endpoint == output_endpoints_.end()) {
            active_output_.reset();
            close_device();
        }
    }

    if (default_changed && !active_output_)
        close_device();
    publish_outputs();
}

void AudioEngine::switch_output(const std::string &key)
{
    std::optional<ma_device_id> target;
    if (!key.empty()) {
        if (!enumerate_outputs()) {
            publish_outputs(true, true);
            return;
        }
        const auto endpoint = std::ranges::find_if(output_endpoints_, [&](const auto &candidate) {
            return candidate.device.key == key;
        });
        if (endpoint == output_endpoints_.end()) {
            publish_outputs(true, true);
            return;
        }
        target = endpoint->id;
    }
    if (suspended()) {
        publish_outputs(true, true);
        return;
    }
    if (key == preferred_output_ && active_output_.has_value() == target.has_value()) {
        publish_outputs(true);
        return;
    }

    if (direct_track_bits_ || (direct_requested() && (!key.empty() || direct_output_enabled()))) {
        if (state() == State::playing)
            state_.store(State::paused);
        close_device();
        active_output_ = target;
        preferred_output_ = key;
        resolve_preferred_output_ = false;
        set_direct_status(DirectStatus::idle);
        publish_outputs(true, false, true);
        return;
    }

    const auto previous = active_output_;
    const auto previous_key = preferred_output_;
    const bool playing_or_paused = state() != State::stopped;
    const auto rate = output_rate_.load();
    close_device();
    active_output_ = target;
    preferred_output_ = key;
    if (init_device(rate, playing_or_paused)) {
        resolve_preferred_output_ = false;
        publish_outputs(true);
        return;
    }

    active_output_ = previous;
    preferred_output_ = previous_key;
    if (playing_or_paused && !init_device(rate) && active_output_) {
        active_output_.reset();
        init_device(rate);
    }
    publish_outputs(true, true);
}

void AudioEngine::publish_outputs(bool selection_finished, bool selection_failed, bool renegotiate)
{
    std::function<void(Outputs)> callback;
    {
        std::lock_guard lock(command_mutex_);
        callback = on_outputs_changed_;
    }
    if (!callback || !dispatch_)
        return;

    Outputs outputs;
    outputs.direct_status = direct_status_;
    outputs.direct_bits = direct_bits_;
    outputs.direct_rate = direct_active() ? device_rate() : 0;
    outputs.processed_fallback = direct_status_ != DirectStatus::idle && !direct_active() && device_rate() != 0;
    outputs.preferred_key = preferred_output_;
    if (active_output_)
        outputs.active_key = preferred_output_;
    outputs.enumeration_failed = output_enumeration_failed_;
    outputs.selection_finished = selection_finished;
    outputs.renegotiate = renegotiate;
    outputs.selection_failed = selection_failed;
    outputs.devices.reserve(output_endpoints_.size());
    for (const auto &endpoint : output_endpoints_)
        outputs.devices.push_back(endpoint.device);

    dispatch_([callback = std::move(callback), outputs = std::move(outputs)]() mutable {
        callback(std::move(outputs));
    });
}

}
