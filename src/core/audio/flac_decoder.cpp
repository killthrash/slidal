#define DR_FLAC_IMPLEMENTATION
#include "flac_decoder.h"

namespace slidal::audio
{

FlacDecoder::FlacDecoder(std::shared_ptr<HttpStream> stream)
    : stream_(std::move(stream))
{
}

FlacDecoder::~FlacDecoder()
{
    if (flac_)
        drflac_close(flac_);
}

std::size_t FlacDecoder::read_proc(void *user, void *destination, std::size_t bytes)
{
    auto *self = static_cast<FlacDecoder *>(user);
    const std::size_t count =
        self->stream_->read_at(static_cast<std::uint64_t>(self->cursor_),
                               static_cast<unsigned char *>(destination), bytes);
    self->cursor_ += static_cast<std::int64_t>(count);
    return count;
}

drflac_bool32 FlacDecoder::seek_proc(void *user, int offset, drflac_seek_origin origin)
{
    auto *self = static_cast<FlacDecoder *>(user);
    std::int64_t target = 0;
    if (origin == DRFLAC_SEEK_SET)
        target = offset;
    else if (origin == DRFLAC_SEEK_CUR)
        target = self->cursor_ + offset;
    else
        return DRFLAC_FALSE;

    if (target < 0)
        return DRFLAC_FALSE;

    self->cursor_ = target;
    self->stream_->reposition(static_cast<std::uint64_t>(target));
    return DRFLAC_TRUE;
}

drflac_bool32 FlacDecoder::tell_proc(void *user, drflac_int64 *cursor)
{
    auto *self = static_cast<FlacDecoder *>(user);
    *cursor = self->cursor_;
    return DRFLAC_TRUE;
}

bool FlacDecoder::open()
{
    flac_ = drflac_open(read_proc, seek_proc, tell_proc, this, nullptr);
    if (!flac_)
        return false;

    channels_ = static_cast<int>(flac_->channels);
    sample_rate_ = static_cast<int>(flac_->sampleRate);
    total_frames_ = flac_->totalPCMFrameCount;
    return channels_ > 0 && sample_rate_ > 0;
}

std::uint64_t FlacDecoder::read_f32(float *destination, std::uint64_t frames)
{
    if (!flac_)
        return 0;
    return drflac_read_pcm_frames_f32(flac_, frames, destination);
}

unsigned FlacDecoder::pcm_bits() const
{
    return flac_ ? flac_->bitsPerSample : 0;
}

std::uint64_t FlacDecoder::read_s32(std::int32_t *destination, std::uint64_t frames)
{
    return drflac_read_pcm_frames_s32(flac_, frames, destination);
}

bool FlacDecoder::seek_frame(std::uint64_t frame)
{
    if (!flac_)
        return false;
    return drflac_seek_to_pcm_frame(flac_, frame) != 0;
}

void FlacDecoder::cancel()
{
    stream_->stop();
}

bool FlacDecoder::failed() const
{
    return stream_->failed();
}

} // namespace slidal::audio
