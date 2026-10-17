#define MINIAUDIO_IMPLEMENTATION
#include "core/audio/audio_ring_buffer.h"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr ma_uint32 k_channels = 2;
constexpr ma_uint32 k_capacity = 4096;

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
    slidal::audio::AudioRingBuffer rb;
    assert(rb.init(ma_format_f32, k_channels, k_capacity));
    std::vector<float> in(k_capacity * k_channels * 2), out(k_capacity * k_channels * 2);
    fill_pattern(in.data(), 4000, 100.0f);
    rb.push(in.data(), 4000);
    std::size_t got = rb.read(out.data(), 4000);
    assert(got == 4000);
    assert(check_pattern(out.data(), 4000, 100.0f));
    rb.uninit();
    std::printf("1. spsc_roundtrip: PASS\n");
    return 0;
}

int test_wrap_push()
{
    slidal::audio::AudioRingBuffer rb;
    assert(rb.init(ma_format_f32, k_channels, k_capacity));
    std::vector<float> in(k_capacity * k_channels * 2), out(k_capacity * k_channels * 2);
    fill_pattern(in.data(), 4000, 200.0f);
    rb.push(in.data(), 3500);
    std::size_t drained = rb.read(out.data(), 3500);
    assert(drained == 3500);
    rb.push(in.data(), 3500);
    std::size_t got = rb.read(out.data(), 3500);
    assert(got == 3500);
    assert(check_pattern(out.data(), 3500, 200.0f));
    rb.uninit();
    std::printf("2. wrap_push: PASS\n");
    return 0;
}

int test_wrap_read()
{
    slidal::audio::AudioRingBuffer rb;
    assert(rb.init(ma_format_f32, k_channels, k_capacity));
    std::vector<float> in(k_capacity * k_channels * 2), out(k_capacity * k_channels * 2);
    fill_pattern(in.data(), 4090, 300.0f);
    rb.push(in.data(), 4090);
    std::size_t got = rb.read(out.data(), 4090);
    assert(got == 4090);
    assert(check_pattern(out.data(), 4090, 300.0f));
    rb.uninit();
    std::printf("3. wrap_read: PASS\n");
    return 0;
}

int test_flush_between_callbacks()
{
    slidal::audio::AudioRingBuffer rb;
    assert(rb.init(ma_format_f32, k_channels, k_capacity));
    constexpr std::size_t k_buf = k_capacity * k_channels * 2;
    std::vector<float> pre(k_buf), post(k_buf), out(k_buf);
    fill_pattern(pre.data(), 2000, 1000.0f);
    fill_pattern(post.data(), 2000, 2000.0f);
    rb.push(pre.data(), 2000);
    std::size_t got = rb.read(out.data(), 1000);
    assert(got == 1000);
    assert(check_pattern(out.data(), 1000, 1000.0f));
    rb.flush();
    rb.push(post.data(), 2000);
    rb.check_flush();
    got = rb.read(out.data(), 2000);
    assert(got == 0);
    assert(rb.available_read() == 0);
    rb.push(post.data(), 2000);
    got = rb.read(out.data(), 2000);
    assert(got == 2000);
    assert(check_pattern(out.data(), 2000, 2000.0f));
    for (std::size_t i = 0; i < 2000 * k_channels; ++i)
        assert(out[i] != 1000.0f + static_cast<float>(i));
    rb.uninit();
    std::printf("4. flush_between_callbacks: PASS\n");
    return 0;
}

int test_flush_while_paused()
{
    slidal::audio::AudioRingBuffer rb;
    assert(rb.init(ma_format_f32, k_channels, k_capacity));
    constexpr std::size_t k_buf = k_capacity * k_channels * 2;
    std::vector<float> pre(k_buf), post(k_buf), out(k_buf);
    fill_pattern(pre.data(), 2000, 5000.0f);
    fill_pattern(post.data(), 2000, 6000.0f);
    rb.push(pre.data(), 2000);
    rb.check_flush();
    rb.flush();
    rb.push(post.data(), 2000);
    rb.check_flush();
    std::size_t got = rb.read(out.data(), 2000);
    assert(got == 0);
    assert(rb.available_read() == 0);
    rb.push(post.data(), 2000);
    got = rb.read(out.data(), 2000);
    assert(got == 2000);
    assert(check_pattern(out.data(), 2000, 6000.0f));
    for (std::size_t i = 0; i < 2000 * k_channels; ++i)
        assert(out[i] != 5000.0f + static_cast<float>(i));
    rb.uninit();
    std::printf("5. flush_while_paused: PASS\n");
    return 0;
}

int test_flush_full_backlog()
{
    slidal::audio::AudioRingBuffer rb;
    assert(rb.init(ma_format_f32, k_channels, k_capacity));
    std::vector<float> out(k_capacity * k_channels * 2);
    fill_pattern(out.data(), k_capacity, 7000.0f);
    rb.push(out.data(), k_capacity);
    assert(rb.available_read() == k_capacity);
    rb.flush();
    rb.check_flush();
    std::memset(out.data(), 0xFF, k_capacity * k_channels * sizeof(float));
    std::size_t got = rb.read(out.data(), 1000);
    assert(got == 0);
    assert(rb.available_read() == 0);
    for (std::size_t i = 0; i < 1000 * k_channels; ++i)
        assert(out[i] != 0.0f);
    rb.uninit();
    std::printf("6. flush_full_backlog: PASS\n");
    return 0;
}

int test_fuzz_invariant()
{
    slidal::audio::AudioRingBuffer rb;
    assert(rb.init(ma_format_f32, k_channels, k_capacity));
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> max_delivered_seq{0};

    std::thread producer([&] {
        std::uint64_t seq = 0;
        std::vector<float> frame(k_channels);
        while (!stop.load(std::memory_order_relaxed)) {
            for (ma_uint32 c = 0; c < k_channels; ++c)
                frame[c] = static_cast<float>(seq);
            rb.push(frame.data(), 1);
            ++seq;
            if ((seq % 500) == 0)
                rb.flush(seq);
        }
    });

    std::thread consumer([&] {
        std::vector<float> out(64 * k_channels);
        std::uint64_t min_allowed = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            std::uint64_t prev_observed = rb.observed_flush_seq();
            rb.check_flush();
            std::size_t got = rb.read(out.data(), 64);
            std::uint64_t cur_observed = rb.observed_flush_seq();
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
    rb.uninit();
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
