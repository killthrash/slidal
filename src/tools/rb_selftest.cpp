#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr ma_uint32 k_channels = 2;
constexpr ma_uint32 k_capacity = 4096;

struct Ring {
    ma_pcm_rb rb;
    std::atomic<std::uint64_t> flush_generation{0};
    std::uint64_t last_seen_flush{0};
    std::atomic<std::uint64_t> flush_seq{0};
    std::atomic<std::uint64_t> observed_flush_seq{0};

    void init()
    {
        if (ma_pcm_rb_init(ma_format_f32, k_channels, k_capacity, nullptr, nullptr, &rb) != MA_SUCCESS)
            std::terminate();
    }
    void uninit() { ma_pcm_rb_uninit(&rb); }

    void flush() { flush_generation.fetch_add(1, std::memory_order_acq_rel); }

    void flush_with_seq(std::uint64_t seq)
    {
        flush_seq.store(seq, std::memory_order_release);
        flush_generation.fetch_add(1, std::memory_order_acq_rel);
    }

    void push(const float *frames, std::size_t count)
    {
        std::size_t written = 0;
        while (written < count) {
            ma_uint32 want = static_cast<ma_uint32>(count - written);
            void *dst = nullptr;
            if (ma_pcm_rb_acquire_write(&rb, &want, &dst) != MA_SUCCESS || want == 0) break;
            std::memcpy(dst, frames + written * k_channels,
                        static_cast<std::size_t>(want) * k_channels * sizeof(float));
            ma_pcm_rb_commit_write(&rb, want);
            written += want;
        }
    }

    std::size_t render(float *out, std::size_t frame_count, bool playing)
    {
        const std::uint64_t gen = flush_generation.load(std::memory_order_acquire);
        if (gen != last_seen_flush) {
            ma_pcm_rb_seek_read(&rb, ma_pcm_rb_available_read(&rb));
            last_seen_flush = gen;
            observed_flush_seq.store(flush_seq.load(std::memory_order_acquire),
                                    std::memory_order_release);
        }

        std::size_t filled = 0;
        if (playing) {
            while (filled < frame_count) {
                ma_uint32 want = static_cast<ma_uint32>(frame_count - filled);
                void *src = nullptr;
                if (ma_pcm_rb_acquire_read(&rb, &want, &src) != MA_SUCCESS || want == 0) break;
                std::memcpy(out + filled * k_channels, src,
                            static_cast<std::size_t>(want) * k_channels * sizeof(float));
                ma_pcm_rb_commit_read(&rb, want);
                filled += want;
            }
        }
        if (filled < frame_count)
            std::memset(out + filled * k_channels, 0,
                        (frame_count - filled) * k_channels * sizeof(float));
        return filled;
    }
};

void fill_pattern(float *buf, std::size_t frames, float seed)
{
    for (std::size_t i = 0; i < frames * k_channels; ++i)
        buf[i] = seed + static_cast<float>(i);
}

bool check_pattern(const float *buf, std::size_t frames, float seed)
{
    for (std::size_t i = 0; i < frames * k_channels; ++i)
        if (buf[i] != seed + static_cast<float>(i)) return false;
    return true;
}

int test_spsc_roundtrip()
{
    Ring r; r.init();
    std::vector<float> in(k_capacity * k_channels * 2), out(k_capacity * k_channels * 2);
    fill_pattern(in.data(), 4000, 100.0f);
    r.push(in.data(), 4000);
    std::size_t got = r.render(out.data(), 4000, true);
    assert(got == 4000);
    assert(check_pattern(out.data(), 4000, 100.0f));
    r.uninit();
    std::printf("1. spsc_roundtrip: PASS\n");
    return 0;
}

int test_wrap_push()
{
    Ring r; r.init();
    std::vector<float> in(k_capacity * k_channels * 2), out(k_capacity * k_channels * 2);
    fill_pattern(in.data(), 4000, 200.0f);
    r.push(in.data(), 3500);
    std::size_t drained = r.render(out.data(), 3500, true);
    assert(drained == 3500);
    r.push(in.data(), 3500);
    std::size_t got = r.render(out.data(), 3500, true);
    assert(got == 3500);
    assert(check_pattern(out.data(), 3500, 200.0f));
    r.uninit();
    std::printf("2. wrap_push: PASS\n");
    return 0;
}

int test_wrap_read()
{
    Ring r; r.init();
    std::vector<float> in(k_capacity * k_channels * 2), out(k_capacity * k_channels * 2);
    fill_pattern(in.data(), 4090, 300.0f);
    r.push(in.data(), 4090);
    std::size_t got = r.render(out.data(), 4090, true);
    assert(got == 4090);
    assert(check_pattern(out.data(), 4090, 300.0f));
    r.uninit();
    std::printf("3. wrap_read: PASS\n");
    return 0;
}

int test_flush_between_callbacks()
{
    Ring r; r.init();
    constexpr std::size_t k_buf = k_capacity * k_channels * 2;
    std::vector<float> pre(k_buf), post(k_buf), out(k_buf);
    fill_pattern(pre.data(), 2000, 1000.0f);
    fill_pattern(post.data(), 2000, 2000.0f);
    r.push(pre.data(), 2000);
    std::size_t got = r.render(out.data(), 1000, true);
    assert(got == 1000);
    assert(check_pattern(out.data(), 1000, 1000.0f));
    r.flush();
    r.push(post.data(), 2000);
    got = r.render(out.data(), 2000, true);
    assert(got == 0);
    assert(ma_pcm_rb_available_read(&r.rb) == 0);
    r.push(post.data(), 2000);
    got = r.render(out.data(), 2000, true);
    assert(got == 2000);
    assert(check_pattern(out.data(), 2000, 2000.0f));
    for (std::size_t i = 0; i < 2000 * k_channels; ++i)
        assert(out[i] != 1000.0f + static_cast<float>(i));
    r.uninit();
    std::printf("4. flush_between_callbacks: PASS\n");
    return 0;
}

int test_flush_while_paused()
{
    Ring r; r.init();
    constexpr std::size_t k_buf = k_capacity * k_channels * 2;
    std::vector<float> pre(k_buf), post(k_buf), out(k_buf);
    fill_pattern(pre.data(), 2000, 5000.0f);
    fill_pattern(post.data(), 2000, 6000.0f);
    r.push(pre.data(), 2000);
    std::size_t got = r.render(out.data(), 1000, false);
    assert(got == 0);
    r.flush();
    r.push(post.data(), 2000);
    got = r.render(out.data(), 2000, true);
    assert(got == 0);
    assert(ma_pcm_rb_available_read(&r.rb) == 0);
    r.push(post.data(), 2000);
    got = r.render(out.data(), 2000, true);
    assert(got == 2000);
    assert(check_pattern(out.data(), 2000, 6000.0f));
    for (std::size_t i = 0; i < 2000 * k_channels; ++i)
        assert(out[i] != 5000.0f + static_cast<float>(i));
    r.uninit();
    std::printf("5. flush_while_paused: PASS\n");
    return 0;
}

int test_flush_full_backlog()
{
    Ring r; r.init();
    std::vector<float> pre(k_capacity * k_channels * 2), out(k_capacity * k_channels * 2);
    fill_pattern(pre.data(), k_capacity, 7000.0f);
    r.push(pre.data(), k_capacity);
    assert(ma_pcm_rb_available_read(&r.rb) == k_capacity);
    r.flush();
    r.render(out.data(), 1000, true);
    assert(ma_pcm_rb_available_read(&r.rb) == 0);
    for (std::size_t i = 0; i < 1000 * k_channels; ++i)
        assert(out[i] == 0.0f);
    r.uninit();
    std::printf("6. flush_full_backlog: PASS\n");
    return 0;
}

int test_fuzz_invariant()
{
    Ring r; r.init();
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> max_delivered_seq{0};

    std::thread producer([&] {
        std::uint64_t seq = 0;
        std::vector<float> frame(k_channels);
        while (!stop.load(std::memory_order_relaxed)) {
            for (ma_uint32 c = 0; c < k_channels; ++c)
                frame[c] = static_cast<float>(seq);
            r.push(frame.data(), 1);
            ++seq;
            if ((seq % 500) == 0)
                r.flush_with_seq(seq);
        }
    });

    std::thread consumer([&] {
        std::vector<float> out(64 * k_channels);
        std::uint64_t min_allowed = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            std::uint64_t prev_observed = r.observed_flush_seq.load(std::memory_order_acquire);
            std::size_t got = r.render(out.data(), 64, true);
            std::uint64_t cur_observed = r.observed_flush_seq.load(std::memory_order_acquire);
            if (cur_observed != prev_observed)
                min_allowed = cur_observed;
            for (std::size_t i = 0; i < got; ++i) {
                std::uint64_t seq = static_cast<std::uint64_t>(out[i * k_channels]);
                std::uint64_t cur_max = max_delivered_seq.load(std::memory_order_relaxed);
                while (seq > cur_max &&
                       !max_delivered_seq.compare_exchange_weak(cur_max, seq,
                                                                 std::memory_order_acq_rel))
                    ;
                assert(seq >= min_allowed && "post-flush frame delivered with pre-flush seq");
            }
        }
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    stop.store(true, std::memory_order_relaxed);
    producer.join();
    consumer.join();
    r.uninit();
    std::printf("7. fuzz_invariant: PASS (max_seq=%llu)\n",
                static_cast<unsigned long long>(max_delivered_seq.load()));
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
#ifdef _WIN32
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (argc > 1 && (std::string{argv[1]} == "--list" || std::string{argv[1]} == "list")) {
        std::printf("1 spsc_roundtrip\n2 wrap_push\n3 wrap_read\n");
        std::printf("4 flush_between_callbacks\n5 flush_while_paused\n");
        std::printf("6 flush_full_backlog\n7 fuzz_invariant\n");
        return 0;
    }
    int rc = 0;
    rc |= test_spsc_roundtrip();
    rc |= test_wrap_push();
    rc |= test_wrap_read();
    rc |= test_flush_between_callbacks();
    rc |= test_flush_while_paused();
    rc |= test_flush_full_backlog();
    rc |= test_fuzz_invariant();
    std::printf("rb_selftest: %s\n", rc == 0 ? "ALL PASS" : "FAIL");
    return rc;
}
