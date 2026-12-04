#pragma once

#include "audio_decoder.h"
#include "stream_source.h"

#include <dr_flac.h>

#include <memory>

namespace slidal::audio
{

class FlacDecoder final : public AudioDecoder
{
  public:
    explicit FlacDecoder(std::shared_ptr<HttpStream> stream);
    ~FlacDecoder() override;

    bool open() override;
    [[nodiscard]] int sample_rate() const override { return sample_rate_; }
    [[nodiscard]] int channels() const override { return channels_; }
    [[nodiscard]] std::uint64_t total_frames() const override { return total_frames_; }
    std::uint64_t read_f32(float *destination, std::uint64_t frames) override;
    [[nodiscard]] unsigned pcm_bits() const override;
    std::uint64_t read_s32(std::int32_t *destination, std::uint64_t frames) override;
    bool seek_frame(std::uint64_t frame) override;
    void cancel() override;
    [[nodiscard]] bool failed() const override;

  private:
    static std::size_t read_proc(void *user, void *destination, std::size_t bytes);
    static drflac_bool32 seek_proc(void *user, int offset, drflac_seek_origin origin);
    static drflac_bool32 tell_proc(void *user, drflac_int64 *cursor);

    std::shared_ptr<HttpStream> stream_;
    drflac *flac_{nullptr};
    std::int64_t cursor_{0};
    int sample_rate_{0};
    int channels_{0};
    std::uint64_t total_frames_{0};
};

} // namespace slidal::audio
