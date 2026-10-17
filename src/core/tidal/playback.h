#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal::tidal {

struct ResolvedTrack {
    std::string url;
    std::array<unsigned char, 16> key{};
    std::array<unsigned char, 16> iv{};
    bool encrypted{false};
    int bit_depth{0};
    int sample_rate{0};
    int bitrate{0};
    std::vector<std::string> dash_segments;
    std::vector<std::uint64_t> dash_segment_starts_ms;
    std::uint64_t dash_duration_ms{0};

    [[nodiscard]] bool is_dash() const { return !dash_segments.empty(); }
};

[[nodiscard]] std::optional<ResolvedTrack> parse_playback_info(const std::string &body);

[[nodiscard]] const char *next_quality(std::string_view quality);

[[nodiscard]] std::string format_quality(int bit_depth, int sample_rate, int bitrate);

} // namespace slidal::tidal
