#pragma once

#include <cstdint>

namespace slidal::audio
{

class AudioDecoder
{
  public:
    virtual ~AudioDecoder() = default;

    virtual bool open() = 0;
    [[nodiscard]] virtual int sample_rate() const = 0;
    [[nodiscard]] virtual int channels() const = 0;
    [[nodiscard]] virtual std::uint64_t total_frames() const = 0;
    virtual std::uint64_t read_f32(float *destination, std::uint64_t frames) = 0;
    [[nodiscard]] virtual unsigned pcm_bits() const { return 0; }
    virtual std::uint64_t read_s32(std::int32_t *, std::uint64_t) { return 0; }
    virtual bool seek_frame(std::uint64_t frame) = 0;
    virtual void cancel() {}
    [[nodiscard]] virtual bool failed() const { return false; }

  protected:
    AudioDecoder() = default;
    AudioDecoder(const AudioDecoder &) = delete;
    AudioDecoder &operator=(const AudioDecoder &) = delete;
};

} // namespace slidal::audio
