#pragma once

#include <array>
#include <atomic>
#include <complex>
#include <cstddef>
#include <vector>

namespace slidal::audio
{

enum class EqShape { bell, low_shelf, high_shelf, low_cut, high_cut };

struct EqBand {
    EqShape shape{EqShape::bell};
    double hz{1000}, gain_db{}, q{1};
    int slope{12};
    bool bypassed{};
    bool operator==(const EqBand &) const = default;
};

struct EqSettings {
    static constexpr int max_bands = 24;
    std::vector<EqBand> bands;
    double preamp_db{};
    bool operator==(const EqSettings &) const = default;
};

struct EqSection {
    double b0{}, b1{}, b2{}, a1{}, a2{};
    bool operator==(const EqSection &) const = default;
    double magnitude_db(std::complex<double> z) const;
};

// Up to eight second-order sections per band for a 96 dB/octave cut.
struct EqPlan {
    std::array<EqSection, EqSettings::max_bands * 8> sections{};
    std::array<int, EqSettings::max_bands> band_ends{};
    int count{};
    double gain{1};
};

EqPlan design_equalizer(const EqSettings &settings, double sample_rate);

class Equalizer
{
  public:
    explicit Equalizer(std::size_t max_channels);
    void publish(const EqPlan &plan); // Producers must serialize calls.
    // Process interleaved PCM in place. Channels must fit the preallocated capacity.
    void process(float *audio, std::size_t frames, std::size_t channels);
    void reset();

  private:
    struct Chain {
        EqPlan plan;
        struct Memory {
            double z1{}, z2{};
        };
        std::vector<Memory> memory;
        double filter(float sample, std::size_t channel, std::size_t stride);
    };

    // Three slots: one owned by the producer, one by the reader, one in transit.
    std::array<EqPlan, 3> slots_;
    int writer_{0}, reader_{1};
    static constexpr int dirty = 4;
    std::atomic<int> mailbox_{2};
    std::array<Chain, 2> chains_;
    const std::size_t max_channels_;
    std::size_t channels_{};
    int active_{}, fade_remaining_{};
    bool fresh_{true};
};

} // namespace slidal::audio
