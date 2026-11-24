#pragma once

#include "fmp4_demux.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct faad_decoder;

namespace slidal::audio
{

class AacDecoder
{
  public:
    AacDecoder() = default;
    ~AacDecoder();
    AacDecoder(const AacDecoder &) = delete;
    AacDecoder &operator=(const AacDecoder &) = delete;

    bool open(const Fmp4TrackConfig &config);
    bool push(const unsigned char *access_unit, std::size_t bytes);
    std::uint64_t pull(float *destination, std::uint64_t frames);

    [[nodiscard]] int sample_rate() const { return sample_rate_; }
    [[nodiscard]] int channels() const { return channels_; }
    [[nodiscard]] bool failed() const { return failed_; }
    [[nodiscard]] const std::string &error() const { return error_; }

  private:
    [[nodiscard]] bool fail(std::string message);

    faad_decoder *decoder_{nullptr};
    std::vector<float> fifo_;
    std::size_t fifo_pos_{0};
    std::vector<unsigned char> pcm_;
    std::uint32_t max_output_bytes_{0};
    int sample_rate_{0};
    int channels_{0};
    bool format_locked_{false};
    bool failed_{false};
    std::string error_;
};

} // namespace slidal::audio
