#include "equalizer.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <numbers>

namespace slidal::audio
{
namespace
{
constexpr double pi = std::numbers::pi;
constexpr int fade_frames = 480;

EqSection normalized(double b0, double b1, double b2, double a0, double a1, double a2)
{
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

void append_band(EqPlan &plan, const EqBand &band, double rate)
{
    if (band.bypassed || band.hz >= rate / 2)
        return;
    const double w = 2 * pi * band.hz / rate;
    const double c = std::cos(w), s = std::sin(w);
    const bool highpass = band.shape == EqShape::low_cut;
    if (highpass || band.shape == EqShape::high_cut) {
        const int order = band.slope / 6;
        if (order % 2) {
            const double k = std::tan(w / 2);
            plan.sections[plan.count++] = normalized(highpass ? 1 : k, highpass ? -1 : k, 0,
                                                      1 + k, k - 1, 0);
        }
        for (int i = 0; i < order / 2; ++i) {
            // Butterworth pole pairs, lowest resonance first.
            const double alpha = s * std::cos((2 * i + 1 + order % 2) * pi / (2 * order));
            const double b = highpass ? (1 + c) / 2 : (1 - c) / 2;
            plan.sections[plan.count++] = normalized(b, highpass ? -2 * b : 2 * b, b,
                                                      1 + alpha, -2 * c, 1 - alpha);
        }
        return;
    }
    if (band.gain_db == 0)
        return;
    const double a = std::pow(10., band.gain_db / 40);
    const double alpha = s / (2 * band.q);
    if (band.shape == EqShape::bell) {
        plan.sections[plan.count++] = normalized(1 + alpha * a, -2 * c, 1 - alpha * a,
                                                  1 + alpha / a, -2 * c, 1 - alpha / a);
        return;
    }
    const double p = a + 1, m = a - 1, t = 2 * std::sqrt(a) * alpha;
    if (band.shape == EqShape::low_shelf)
        plan.sections[plan.count++] = normalized(a * (p - m * c + t), 2 * a * (m - p * c), a * (p - m * c - t),
                                                  p + m * c + t, -2 * (m + p * c), p + m * c - t);
    else
        plan.sections[plan.count++] = normalized(a * (p + m * c + t), -2 * a * (m + p * c), a * (p + m * c - t),
                                                  p - m * c + t, 2 * (m - p * c), p - m * c - t);
}
} // namespace

EqPlan design_equalizer(const EqSettings &settings, double sample_rate)
{
    EqPlan plan;
    plan.gain = std::pow(10., settings.preamp_db / 20);
    for (std::size_t i = 0; i < settings.bands.size(); ++i) {
        append_band(plan, settings.bands[i], sample_rate);
        plan.band_ends[i] = plan.count;
    }
    return plan;
}

double EqSection::magnitude_db(std::complex<double> z) const
{
    return 20 * std::log10(std::abs((b0 + z * (b1 + z * b2)) / (1. + z * (a1 + z * a2))));
}

Equalizer::Equalizer(std::size_t max_channels)
    : max_channels_(max_channels)
{
    for (auto &chain : chains_)
        chain.memory.resize(EqPlan{}.sections.size() * max_channels_);
}

void Equalizer::publish(const EqPlan &plan)
{
    slots_[writer_] = plan;
    writer_ = mailbox_.exchange(writer_ | dirty, std::memory_order_acq_rel) & ~dirty;
}

void Equalizer::reset()
{
    if (fade_remaining_)
        active_ ^= 1;
    fade_remaining_ = 0;
    auto &memory = chains_[active_].memory;
    std::fill(memory.begin(), memory.end(), Chain::Memory{});
    fresh_ = true;
}

double Equalizer::Chain::filter(float sample, std::size_t channel, std::size_t stride)
{
    double out = sample * plan.gain;
    for (int i = 0; i < plan.count; ++i) {
        const auto &c = plan.sections[i];
        auto &state = memory[i * stride + channel];
        const double y = c.b0 * out + state.z1;
        state.z1 = c.b1 * out - c.a1 * y + state.z2;
        state.z2 = c.b2 * out - c.a2 * y;
        out = y;
    }
    return out;
}

void Equalizer::process(float *audio, std::size_t frames, std::size_t channels)
{
    assert(channels <= max_channels_);
    if (!frames || !channels || channels > max_channels_)
        return;
    if (channels != channels_) {
        reset();
        channels_ = channels;
    }
    if (!fade_remaining_ && (mailbox_.load(std::memory_order_acquire) & dirty)) {
        reader_ = mailbox_.exchange(reader_, std::memory_order_acq_rel) & ~dirty;
        auto &next = chains_[active_ ^ 1];
        next.plan = slots_[reader_];
        // Unchanged upstream filters have already processed the correct input.
        const auto &current = chains_[active_];
        int shared = 0;
        while (current.plan.gain == next.plan.gain && shared < current.plan.count &&
               shared < next.plan.count && current.plan.sections[shared] == next.plan.sections[shared]) {
            ++shared;
        }
        std::copy_n(current.memory.begin(), shared * max_channels_, next.memory.begin());
        std::fill(next.memory.begin() + shared * max_channels_,
                  next.memory.begin() + next.plan.count * max_channels_, Chain::Memory{});
        if (fresh_)
            active_ ^= 1;
        else
            fade_remaining_ = fade_frames;
    }
    fresh_ = false;
    for (std::size_t i = 0; i < frames; ++i, audio += channels) {
        auto &current = chains_[active_];
        if (!fade_remaining_ && current.plan.count == 0 && current.plan.gain == 1)
            return;
        if (fade_remaining_) {
            auto &next = chains_[active_ ^ 1];
            const double mix = 1. - double(--fade_remaining_) / fade_frames;
            for (std::size_t ch = 0; ch < channels; ++ch) {
                const double previous = current.filter(audio[ch], ch, max_channels_);
                const double updated = next.filter(audio[ch], ch, max_channels_);
                audio[ch] = static_cast<float>(previous + mix * (updated - previous));
            }
            if (!fade_remaining_)
                active_ ^= 1;
        } else {
            for (std::size_t ch = 0; ch < channels; ++ch)
                audio[ch] = static_cast<float>(current.filter(audio[ch], ch, max_channels_));
        }
    }
}

} // namespace slidal::audio
