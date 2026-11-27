#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <complex>
#include <numbers>
#include <string>

namespace slidal::audio
{

class SpectrumAnalyzer
{
  public:
    static constexpr std::size_t max_frames = 16384;

    void configure(double sample_rate)
    {
        if (sample_rate == rate_)
            return;
        rate_ = sample_rate;
        frames_ = rate_ > 120000 ? 16384 : rate_ > 60000 ? 8192 : 4096;
        for (std::size_t i = 0, reversed = 0; i < frames_; ++i) {
            order_[i] = reversed;
            auto bit = frames_ / 2;
            while (bit && (reversed & bit)) {
                reversed ^= bit;
                bit /= 2;
            }
            reversed ^= bit;
            window_[i] = 0.5f - 0.5f * std::cos(2 * std::numbers::pi_v<float> * i / (frames_ - 1));
        }
        for (std::size_t i = 0; i < frames_ / 2; ++i)
            twiddle_[i] = std::polar(1.f, -2 * std::numbers::pi_v<float> * i / frames_);
        for (int i = 0; i <= intervals; ++i)
            bands_[i] = {bin_at(i - 1.), bin_at(i), bin_at(i + 1.)};
        reset();
    }

    void reset()
    {
        samples_.fill({});
        levels_.fill(floor_db);
        head_ = 0;
    }

    void append(float left, float right)
    {
        samples_[head_] = {left, right};
        head_ = (head_ + 1) & (frames_ - 1);
    }

    std::string path(double elapsed)
    {
        // Pack stereo into one FFT. The mirror-bin pair recovers the mean channel power.
        for (std::size_t i = 0; i < frames_; ++i)
            fft_[order_[i]] = samples_[(head_ + i) & (frames_ - 1)] * window_[i];
        for (std::size_t width = 2; width <= frames_; width *= 2) {
            const auto half = width / 2;
            for (std::size_t start = 0; start < frames_; start += width) {
                for (std::size_t i = start; i < start + half; ++i) {
                    const auto even = fft_[i];
                    const auto odd = fft_[i + half] * twiddle_[(i - start) * (frames_ / width)];
                    fft_[i] = even + odd;
                    fft_[i + half] = even - odd;
                }
            }
        }

        const float attack = 1 - std::exp(-elapsed / 0.020);
        const float release = 1 - std::exp(-elapsed / 0.110);
        for (std::size_t bin = 1; bin <= frames_ / 2; ++bin)
            power_[bin] = bin_power(bin);

        for (int i = 0; i <= intervals; ++i) {
            const auto [low, center, high] = bands_[i];
            float power = 0;
            if (center <= frames_ / 2) {
                float weight_sum = 0;
                const int last = std::min<int>(frames_ / 2, high);
                for (int bin = std::max(1, static_cast<int>(std::ceil(low))); bin <= last; ++bin) {
                    const float weight = bin < center ? (bin - low) / (center - low)
                                                      : (high - bin) / (high - center);
                    power += weight * power_[bin];
                    weight_sum += weight;
                }
                if (weight_sum > 0) {
                    power /= weight_sum;
                } else {
                    const auto below = std::clamp<int>(center, 1, frames_ / 2);
                    power = std::lerp(power_[below], power_[std::min<int>(below + 1, frames_ / 2)],
                                      std::max(0.0, center - below));
                }
            }
            const float db = std::clamp(10 * std::log10(std::max(power, 1e-9f)), floor_db, 0.f);
            auto &level = levels_[i];
            level += (db - level) * (db > level ? attack : release);
        }

        // A zero slope at extrema keeps cubic segments inside the measured range.
        const auto slope = [this](int i) {
            if (i == 0 || i == intervals)
                return 0.f;
            const float left = levels_[i] - levels_[i - 1];
            const float right = levels_[i + 1] - levels_[i];
            return left * right > 0 ? 2 * left * right / (left + right) : 0.f;
        };
        std::string result;
        result.reserve(7500);
        const auto point = [&](char command, double index, double db) {
            if (command)
                result += command;
            const auto append = [&](double coordinate) {
                char buffer[16];
                const auto formatted = std::to_chars(buffer, buffer + sizeof(buffer), coordinate,
                                                     std::chars_format::fixed, 1);
                result.append(buffer, formatted.ptr);
                result += ' ';
            };
            append(index * 1000 / intervals);
            append(240 * db / floor_db);
        };
        point('M', 0, levels_[0]);
        for (int i = 0; i < intervals; ++i) {
            point('C', i + 1. / 3, levels_[i] + slope(i) / 3);
            point(0, i + 2. / 3, levels_[i + 1] - slope(i + 1) / 3);
            point(0, i + 1, levels_[i + 1]);
        }
        return result;
    }

  private:
    static constexpr float floor_db = -84;
    static constexpr int intervals = 192;

    double bin_at(double point) const
    {
        return 20 * std::pow(1000, point / intervals) * frames_ / rate_;
    }

    float bin_power(std::size_t bin) const
    {
        const float normalization = 4.0f / (frames_ - 1);
        return (std::norm(fft_[bin]) + std::norm(fft_[frames_ - bin])) *
            (0.25f * normalization * normalization);
    }

    double rate_{};
    std::size_t frames_{4096}, head_{};
    std::array<float, max_frames> window_{};
    std::array<std::size_t, max_frames> order_{};
    std::array<std::complex<float>, max_frames / 2> twiddle_{};
    std::array<std::complex<float>, max_frames> samples_{}, fft_{};
    std::array<float, max_frames / 2 + 1> power_{};
    std::array<float, intervals + 1> levels_{};
    std::array<std::array<double, 3>, intervals + 1> bands_{};
};

} // namespace slidal::audio
