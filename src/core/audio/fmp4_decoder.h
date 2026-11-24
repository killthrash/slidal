#pragma once

#include "audio_decoder.h"
#include "aac_decoder.h"
#include "fmp4_demux.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace slidal::audio
{

class DashStream;
class AacDecoder;

class Fmp4Decoder final : public AudioDecoder
{
  public:
    Fmp4Decoder(std::shared_ptr<DashStream> stream, std::vector<std::string> segment_urls,
                std::vector<std::uint64_t> segment_starts_ms, std::uint64_t duration_hint_ms);
    ~Fmp4Decoder() override;

    bool open() override;
    [[nodiscard]] int sample_rate() const override { return decoder_ ? decoder_->sample_rate() : sample_rate_; }
    [[nodiscard]] int channels() const override { return decoder_ ? decoder_->channels() : channels_; }
    [[nodiscard]] std::uint64_t total_frames() const override { return total_frames_; }
    std::uint64_t read_f32(float *destination, std::uint64_t frames) override;
    bool seek_frame(std::uint64_t frame) override;
    void cancel() override;
    [[nodiscard]] bool failed() const override;
    [[nodiscard]] const std::string &error() const { return error_; }

  private:
    class StreamReader final : public Fmp4ByteReader
    {
      public:
        explicit StreamReader(DashStream &stream) : stream_(stream) {}
        std::size_t read_at(std::uint64_t offset, unsigned char *destination,
                            std::size_t bytes) override;

      private:
        DashStream &stream_;
    };

    bool feed();
    bool skip_to(std::uint64_t ticks);
    bool restart_at(std::size_t media_segment_index);
    bool read_au(const Fmp4AccessUnit &au);
    [[nodiscard]] bool fail(std::string message);

    std::shared_ptr<DashStream> stream_;
    std::vector<std::string> segment_urls_;
    std::vector<std::uint64_t> segment_starts_ms_;
    std::uint64_t duration_hint_ms_{0};

    std::unique_ptr<StreamReader> reader_;
    std::unique_ptr<Fmp4Demux> demux_;
    std::unique_ptr<AacDecoder> decoder_;
    Fmp4TrackConfig config_;

    std::vector<Fmp4AccessUnit> au_batch_;
    std::size_t au_index_{0};
    std::size_t batches_parsed_{0};
    std::size_t media_segments_{0};
    std::vector<unsigned char> au_bytes_;

    int sample_rate_{0};
    int channels_{0};
    std::uint64_t total_frames_{0};
    std::uint64_t decoded_frames_{0};
    bool at_end_{false};
    bool failed_{false};
    std::string error_;
    std::atomic<bool> cancelled_{false};
};

} // namespace slidal::audio
