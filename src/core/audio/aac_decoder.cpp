#include "aac_decoder.h"

#include <faad3.h>

#include <algorithm>
#include <cstring>

namespace slidal::audio {

AacDecoder::~AacDecoder()
{
    if (decoder_)
        faad_decoder_close(&decoder_);
}

bool AacDecoder::fail(std::string message)
{
    failed_ = true;
    if (error_.empty())
        error_ = std::move(message);
    return false;
}

bool AacDecoder::open(const Fmp4TrackConfig &config)
{
    faad_config init{};
    if (faad_config_init(&init, sizeof(init)) != FAAD_OK)
        return fail("faad config init failed");
    init.stream_format = FAAD_STREAM_RAW;
    init.output_format = FAAD_OUTPUT_FLOAT;
    init.downmix_mode = FAAD_DOWNMIX_NONE;

    const faad_status status = faad_decoder_open(
        &init, config.audio_specific_config.data(),
        static_cast<std::uint32_t>(config.audio_specific_config.size()), &decoder_);
    if (status != FAAD_OK) {
        decoder_ = nullptr;
        return fail(std::string{"faad open failed: "} + faad_strerror(status));
    }

    faad_stream_info info{};
    info.struct_size = sizeof(info);
    if (faad_decoder_get_info(decoder_, &info) != FAAD_OK || info.sample_rate == 0
        || info.channels == 0)
        return fail("faad reported an unusable stream format");

    sample_rate_ = static_cast<int>(info.sample_rate);
    channels_ = static_cast<int>(info.channels);
    max_output_bytes_ = info.max_output_bytes;
    pcm_.resize(max_output_bytes_ ? max_output_bytes_ : 2048u * 8u * sizeof(float));
    return true;
}

bool AacDecoder::push(const unsigned char *access_unit, std::size_t bytes)
{
    if (failed_)
        return false;

    std::uint32_t consumed = 0;
    std::uint32_t written = 0;
    std::uint32_t flags = 0;
    const faad_status status =
        faad_decode_frame(decoder_, access_unit, static_cast<std::uint32_t>(bytes), &consumed,
                          pcm_.data(), static_cast<std::uint32_t>(pcm_.size()), &written, &flags);
    if (status != FAAD_OK && status != FAAD_ERR_NEED_MORE_DATA)
        return fail(std::string{"faad decode failed: "} + faad_strerror(status));

    if (flags & FAAD_FRAME_FORMAT_CHANGED) {
        faad_stream_info info{};
        info.struct_size = sizeof(info);
        if (faad_decoder_get_info(decoder_, &info) != FAAD_OK)
            return fail("faad get_info failed after format change");
        if (format_locked_
            && (static_cast<int>(info.sample_rate) != sample_rate_
                || static_cast<int>(info.channels) != channels_))
            return fail("output format changed mid-stream");
        sample_rate_ = static_cast<int>(info.sample_rate);
        channels_ = static_cast<int>(info.channels);
        format_locked_ = true;
    }

    if (written > 0) {
        const float *frames = reinterpret_cast<const float *>(pcm_.data());
        fifo_.insert(fifo_.end(), frames, frames + written / sizeof(float));
    }
    return true;
}

std::uint64_t AacDecoder::pull(float *destination, std::uint64_t frames)
{
    if (failed_ || channels_ <= 0 || fifo_pos_ >= fifo_.size())
        return 0;

    const std::size_t available = (fifo_.size() - fifo_pos_) / static_cast<std::size_t>(channels_);
    const std::size_t taken =
        static_cast<std::size_t>(std::min<std::uint64_t>(frames, available));
    std::memcpy(destination, fifo_.data() + fifo_pos_, taken * channels_ * sizeof(float));
    fifo_pos_ += taken * channels_;
    if (fifo_pos_ >= fifo_.size()) {
        fifo_.clear();
        fifo_pos_ = 0;
    }
    return taken;
}

} // namespace slidal::audio
