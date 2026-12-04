#pragma once

#include <miniaudio.h>

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace slidal::audio
{

class AudioRingBuffer
{
  public:
    bool init(ma_format format, ma_uint32 channels, ma_uint32 capacity, void *storage = nullptr)
    {
        frame_bytes_ = ma_get_bytes_per_frame(format, channels);
        return ma_pcm_rb_init(format, channels, capacity, storage, nullptr, &rb_) == MA_SUCCESS;
    }

    void uninit() { ma_pcm_rb_uninit(&rb_); }

    void flush(std::uint64_t seq = 0)
    {
        flush_seq_.store(seq, std::memory_order_release);
        flush_generation_.fetch_add(1, std::memory_order_acq_rel);
    }

    std::uint64_t generation() const
    {
        return flush_generation_.load(std::memory_order_acquire);
    }

    std::uint64_t observed_generation() const
    {
        return flush_observed_gen_.load(std::memory_order_acquire);
    }

    std::uint64_t observed_flush_seq() const
    {
        return flush_observed_seq_.load(std::memory_order_acquire);
    }

    bool check_flush()
    {
        const std::uint64_t gen = flush_generation_.load(std::memory_order_acquire);
        if (gen != last_seen_flush_gen_) {
            ma_pcm_rb_seek_read(&rb_, ma_pcm_rb_available_read(&rb_));
            last_seen_flush_gen_ = gen;
            flush_observed_gen_.store(gen, std::memory_order_release);
            flush_observed_seq_.store(flush_seq_.load(std::memory_order_acquire),
                                      std::memory_order_release);
            return true;
        }
        return false;
    }

    std::size_t read(void *out, std::size_t frame_count)
    {
        std::size_t filled = 0;
        while (filled < frame_count) {
            ma_uint32 want = static_cast<ma_uint32>(frame_count - filled);
            void *src = nullptr;
            if (ma_pcm_rb_acquire_read(&rb_, &want, &src) != MA_SUCCESS || want == 0)
                break;
            std::memcpy(static_cast<std::byte *>(out) + filled * frame_bytes_, src,
                        static_cast<std::size_t>(want) * frame_bytes_);
            ma_pcm_rb_commit_read(&rb_, want);
            filled += want;
        }
        return filled;
    }

    void push(const void *frames, std::size_t count)
    {
        std::size_t written = 0;
        while (written < count) {
            ma_uint32 want = static_cast<ma_uint32>(count - written);
            void *dst = nullptr;
            if (ma_pcm_rb_acquire_write(&rb_, &want, &dst) != MA_SUCCESS || want == 0)
                break;
            std::memcpy(dst, static_cast<const std::byte *>(frames) + written * frame_bytes_,
                        static_cast<std::size_t>(want) * frame_bytes_);
            ma_pcm_rb_commit_write(&rb_, want);
            written += want;
        }
    }

    ma_uint32 available_read() { return ma_pcm_rb_available_read(&rb_); }

  private:
    ma_pcm_rb rb_;
    ma_uint32 frame_bytes_{0};
    std::atomic<std::uint64_t> flush_generation_{0};
    std::uint64_t last_seen_flush_gen_{0};
    std::atomic<std::uint64_t> flush_observed_gen_{0};
    std::atomic<std::uint64_t> flush_seq_{0};
    std::atomic<std::uint64_t> flush_observed_seq_{0};
};

} // namespace slidal::audio
