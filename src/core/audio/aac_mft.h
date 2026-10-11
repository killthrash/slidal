#pragma once

#include "fmp4_demux.h"

#include <cstdint>
#include <string>
#include <vector>

struct IMFTransform;
struct IMFMediaBuffer;
struct IMFSample;

namespace slidal::audio {

class AacMft {
public:
    AacMft() = default;
    ~AacMft();
    AacMft(const AacMft &) = delete;
    AacMft &operator=(const AacMft &) = delete;

    bool open(const Fmp4TrackConfig &config);
    bool push(const unsigned char *access_unit, std::size_t bytes);
    std::uint64_t pull(float *destination, std::uint64_t frames);

    [[nodiscard]] int sample_rate() const { return sample_rate_; }
    [[nodiscard]] int channels() const { return channels_; }
    [[nodiscard]] bool failed() const { return failed_; }
    [[nodiscard]] const std::string &error() const { return error_; }

private:
    void release();
    bool configure_output();
    bool drain_output();
    [[nodiscard]] bool fail(std::string message);

    IMFTransform *transform_{nullptr};
    IMFSample *input_sample_{nullptr};
    IMFMediaBuffer *input_buffer_{nullptr};
    IMFSample *output_sample_{nullptr};
    IMFMediaBuffer *output_buffer_{nullptr};
    std::vector<float> fifo_;
    std::size_t fifo_pos_{0};
    std::uint64_t stream_time_{0};
    std::uint64_t au_duration_{0};
    std::uint32_t pushes_without_output_{0};
    std::uint32_t output_buffer_size_{0};
    bool provides_output_{false};
    bool output_float_{false};
    int sample_rate_{0};
    int channels_{0};
    bool needs_input_{true};
    bool mf_started_{false};
    bool failed_{false};
    std::string error_;
};

} // namespace slidal::audio
