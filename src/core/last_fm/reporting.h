#pragma once

#include <string>
#include <string_view>

namespace slidal::last_fm
{

struct TrackMetadata {
    std::string artist;
    std::string title;
    std::string album;
    int duration_seconds{};
    int track_number{};
};

enum class ReportResult {
    delivered,
    rejected,
    retry,
    session_invalid,
    no_session,
};

[[nodiscard]] ReportResult report_playback(const TrackMetadata &track,
                                           std::string_view timestamp,
                                           std::string_view key);

}
