#include "fmp4_decoder.h"

#include "aac_decoder.h"
#include "dash_stream.h"

#include <algorithm>

namespace slidal::audio {

namespace {

constexpr std::uint64_t k_aac_frame_samples = 1024;

} // namespace

Fmp4Decoder::Fmp4Decoder(std::shared_ptr<DashStream> stream,
                         std::vector<std::string> segment_urls,
                         std::vector<std::uint64_t> segment_starts_ms,
                         std::uint64_t duration_hint_ms)
    : stream_(std::move(stream)),
      segment_urls_(std::move(segment_urls)),
      segment_starts_ms_(std::move(segment_starts_ms)),
      duration_hint_ms_(duration_hint_ms)
{
}

Fmp4Decoder::~Fmp4Decoder() = default;

std::size_t Fmp4Decoder::StreamReader::read_at(std::uint64_t offset, unsigned char *destination,
                                               std::size_t bytes)
{
    return stream_.read_at(offset, destination, bytes);
}

bool Fmp4Decoder::fail(std::string message)
{
    failed_ = true;
    if (error_.empty())
        error_ = std::move(message);
    return false;
}

bool Fmp4Decoder::open()
{
    reader_ = std::make_unique<StreamReader>(*stream_);
    demux_ = std::make_unique<Fmp4Demux>();
    if (!demux_->open(*reader_))
        return fail(demux_->error());
    config_ = demux_->config();
    if (stream_->segment_count() < 2)
        return fail("no media segments");
    media_segments_ = stream_->segment_count() - 1;
    decoder_ = std::make_unique<AacDecoder>();
    if (!decoder_->open(config_))
        return fail(decoder_->error());
    sample_rate_ = decoder_->sample_rate();
    channels_ = decoder_->channels();
    if (sample_rate_ <= 0 || channels_ <= 0)
        return fail("decoder reported an unusable output format");
    total_frames_ = duration_hint_ms_ * static_cast<std::uint64_t>(sample_rate_) / 1000;
    return true;
}

bool Fmp4Decoder::read_au(const Fmp4AccessUnit &au)
{
    au_bytes_.resize(au.size);
    std::size_t filled = 0;
    while (filled < au.size) {
        const std::size_t taken =
            stream_->read_at(au.offset + filled, au_bytes_.data() + filled, au.size - filled);
        if (taken == 0)
            return fail("unexpected end of stream reading access unit");
        filled += taken;
    }
    return true;
}

bool Fmp4Decoder::feed()
{
    if (at_end_ || failed_)
        return false;
    while (au_index_ >= au_batch_.size()) {
        if (batches_parsed_ >= media_segments_) {
            at_end_ = true;
            return false;
        }
        if (!demux_->next_batch(au_batch_))
            return fail(demux_->error().empty() ? "demuxer ended unexpectedly"
                                                : demux_->error());
        ++batches_parsed_;
        au_index_ = 0;
    }
    const Fmp4AccessUnit &au = au_batch_[au_index_];
    if (!read_au(au))
        return false;
    if (!decoder_->push(au_bytes_.data(), au_bytes_.size()))
        return fail(decoder_->error());
    ++au_index_;
    return true;
}

std::uint64_t Fmp4Decoder::read_f32(float *destination, std::uint64_t frames)
{
    if (failed_ || cancelled_.load(std::memory_order_relaxed))
        return 0;
    const std::size_t channels = static_cast<std::size_t>(channels_);
    std::uint64_t filled = 0;
    while (filled < frames && !cancelled_.load(std::memory_order_relaxed)) {
        const std::uint64_t got = decoder_->pull(destination + filled * channels, frames - filled);
        if (got > 0) {
            filled += got;
            decoded_frames_ += got;
            continue;
        }
        if (decoder_->failed()) {
            error_ = decoder_->error();
            failed_ = true;
            break;
        }
        if (failed_ || at_end_ || !feed())
            break;
    }
    return filled;
}

bool Fmp4Decoder::skip_to(std::uint64_t ticks)
{
    const std::uint64_t au_ticks = k_aac_frame_samples * config_.media_timescale
                                 / static_cast<std::uint64_t>(config_.sample_rate);
    for (;;) {
        if (au_index_ < au_batch_.size()) {
            if (au_batch_[au_index_].decode_time + au_ticks > ticks)
                return true;
            ++au_index_;
            continue;
        }
        if (batches_parsed_ >= media_segments_) {
            at_end_ = true;
            return true;
        }
        if (!demux_->next_batch(au_batch_))
            return fail(demux_->error());
        ++batches_parsed_;
        au_index_ = 0;
    }
}

bool Fmp4Decoder::restart_at(std::size_t media_segment_index)
{
    stream_->stop();
    std::vector<std::string> remaining;
    remaining.reserve(segment_urls_.size() - media_segment_index);
    remaining.push_back(segment_urls_.front());
    remaining.insert(remaining.end(),
                     segment_urls_.begin()
                         + static_cast<std::ptrdiff_t>(media_segment_index + 1),
                     segment_urls_.end());
    auto stream = std::make_shared<DashStream>(std::move(remaining));
    auto reader = std::make_unique<StreamReader>(*stream);
    auto demux = std::make_unique<Fmp4Demux>();
    if (!demux->open(*reader))
        return fail(demux->error());
    auto decoder = std::make_unique<AacDecoder>();
    if (!decoder->open(config_))
        return fail(decoder->error());
    stream_ = std::move(stream);
    reader_ = std::move(reader);
    demux_ = std::move(demux);
    decoder_ = std::move(decoder);
    media_segments_ = segment_urls_.size() - media_segment_index - 1;
    au_batch_.clear();
    au_index_ = 0;
    batches_parsed_ = 0;
    at_end_ = false;
    return true;
}

bool Fmp4Decoder::seek_frame(std::uint64_t frame)
{
    if (failed_ || cancelled_.load(std::memory_order_relaxed))
        return false;
    if (frame == 0 && decoded_frames_ == 0)
        return true;
    const std::uint64_t target_ms = frame * 1000ULL / static_cast<std::uint64_t>(sample_rate_);
    std::size_t covering = 0;
    while (covering + 1 < segment_starts_ms_.size()
           && segment_starts_ms_[covering + 1] <= target_ms)
        ++covering;
    if (!restart_at(covering))
        return false;
    if (!skip_to(target_ms * config_.media_timescale / 1000))
        return false;
    decoded_frames_ = frame;
    return true;
}

void Fmp4Decoder::cancel()
{
    cancelled_.store(true, std::memory_order_relaxed);
    stream_->stop();
}

bool Fmp4Decoder::failed() const
{
    return failed_;
}

} // namespace slidal::audio
