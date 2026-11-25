#pragma once

#include "audio_decoder.h"
#include "audio_ring_buffer.h"
#include "core/dispatch.h"

#include <miniaudio.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace slidal::audio
{

class AudioEngine
{
  public:
    enum class State { stopped,
                       paused,
                       playing };

    enum class Error { no_output_device, conversion_failed, stream_failed, decode_failed, seek_failed };

    explicit AudioEngine(Dispatcher dispatch);
    ~AudioEngine();

    [[nodiscard]] bool ready() const { return init_ok_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::string device_error();

    void load(std::unique_ptr<AudioDecoder> decoder, bool play, float gain_db = 0.0f);
    void load_next(std::unique_ptr<AudioDecoder> decoder, float gain_db = 0.0f);
    void abandon_next();
    void play();
    void pause();
    void stop();
    void seek_ms(std::uint64_t milliseconds);
    void set_volume(float volume);
    void set_gain_db(float gain_db);
    void suspend();
    void resume();
    void invalidate_device();

    [[nodiscard]] std::uint64_t position_ms() const;
    [[nodiscard]] std::uint64_t duration_ms() const
    {
        return duration_ms_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] State state() const { return state_.load(std::memory_order_relaxed); }

    void set_on_finished(std::function<void()> on_finished);
    void set_on_advanced(std::function<void()> on_advanced);
    void set_on_error(std::function<void(Error)> on_error);

  private:
    struct Command {
        enum class Kind { load,
                          play,
                          pause,
                          stop,
                          seek,
                          suspend,
                          set_volume,
                          rebuild } kind;
        std::unique_ptr<AudioDecoder> decoder;
        bool play{false};
        std::uint64_t target_ms{0};
        float volume{0};
        float gain_db{0};
        std::shared_ptr<std::promise<void>> done;
    };

    static void render_trampoline(ma_device *device, void *output, const void *input,
                                  ma_uint32 frame_count);
    void render(float *output, ma_uint32 frame_count);
    void run(std::stop_token stop);
    bool init_device();
    void ensure_device_running(std::stop_token stop);
    void execute(Command command, const std::function<void(Error)> &on_error);
    void decode_chunk();
    bool decode_ready() const;
    bool configure_converter(std::uint64_t input_rate, std::uint64_t input_channels);
    std::uint64_t converter_rate_{0};
    std::uint64_t converter_channels_{0};
    void flush_ring();
    void push_frames(const float *frames, std::size_t count);
    void prepare_loop(std::stop_token stop);
    void begin_splice();
    void complete_splice();
    void detach_splice();
    void drain_retired();

    Dispatcher dispatch_;
    std::function<void()> on_finished_;
    std::function<void()> on_advanced_;
    std::function<void(Error)> on_error_;

    ma_device device_;
    ma_data_converter converter_;
    bool converter_active_{false};
    std::vector<float> input_scratch_;
    std::vector<float> output_scratch_;
    std::uint64_t output_rate_{48000};
    std::uint64_t output_channels_{2};
    std::uint64_t ring_capacity_{192000};
    AudioRingBuffer rb_;

    bool prebuffering_{false};

    std::mutex command_mutex_;
    std::condition_variable_any command_cv_;
    std::deque<Command> commands_;
    std::atomic<bool> stopped_{false};
    std::atomic<bool> suspended_{false};

    std::unique_ptr<AudioDecoder> decoder_;
    std::unique_ptr<AudioDecoder> pending_next_;
    std::atomic<bool> pending_present_{false};
    std::unique_ptr<AudioDecoder> next_decoder_;
    std::atomic<bool> next_ready_{false};
    std::atomic<bool> prepare_busy_{false};
    std::uint64_t prepare_generation_{0};
    std::condition_variable_any prepare_cv_;
    std::jthread prepare_;
    AudioDecoder *preparing_{nullptr};
    AudioDecoder *seeking_{nullptr};
    std::vector<std::unique_ptr<AudioDecoder>> retired_;

    std::atomic<bool> splicing_{false};
    std::uint64_t pending_boundary_{0};
    std::atomic<std::uint64_t> active_start_{0};

    std::uint64_t decoder_rate_{0};
    bool decode_done_{false};
    bool failed_{false};
    bool finished_posted_{false};
    std::atomic<std::uint64_t> consumed_{0};
    std::atomic<std::uint64_t> duration_ms_{0};
    std::atomic<float> volume_{1.0f};
    std::atomic<float> gain_linear_{1.0f};
    std::atomic<float> pending_gain_linear_{1.0f};
    std::atomic<std::uint64_t> pending_gain_boundary_{0};
    std::atomic<bool> pending_gain_swap_{false};
    float next_gain_db_{0};
    std::atomic<bool> init_ok_{false};
    std::atomic<bool> device_error_reported_{false};
    std::string device_error_;
    std::atomic<State> state_{State::stopped};
    std::jthread worker_;
};

} // namespace slidal::audio
