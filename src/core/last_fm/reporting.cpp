#include "reporting.h"
#include "auth.h"
#include "request.h"

#include <cstdint>
#include <utility>

namespace slidal::last_fm
{

ReportResult report_playback(const TrackMetadata &track, std::string_view timestamp,
                             std::string_view key)
{
    if (key.empty())
        return ReportResult::no_session;
    if (track.artist.empty() || track.title.empty())
        return ReportResult::rejected;

    Parameters params{{"method", timestamp.empty() ? "track.updateNowPlaying" : "track.scrobble"},
                      {"artist", track.artist}, {"track", track.title}, {"sk", std::string{key}}};
    if (!track.album.empty())
        params.emplace("album", track.album);
    if (track.duration_seconds > 0)
        params.emplace("duration", std::to_string(track.duration_seconds));
    if (track.track_number > 0)
        params.emplace("trackNumber", std::to_string(track.track_number));
    if (!timestamp.empty())
        params.emplace("timestamp", timestamp);

    simdjson::dom::parser parser;
    simdjson::dom::element root;
    long status = 0;
    const bool parsed = request(parser, root, std::move(params), true, status);
    std::int64_t code = 0;
    if (parsed && root["error"].get_int64().get(code) == simdjson::SUCCESS) {
        if (code == 9) {
            if (!invalidate_session(key))
                return ReportResult::retry;
            return ReportResult::session_invalid;
        }
        if (code == 11 || code == 16 || code == 29)
            return ReportResult::retry;
        return ReportResult::rejected;
    }
    if (status == 0 || status == 408 || status == 429 || status >= 500)
        return ReportResult::retry;
    if (status != 200)
        return ReportResult::rejected;
    if (!parsed)
        return ReportResult::retry;
    if (timestamp.empty())
        return ReportResult::delivered;

    std::int64_t accepted = 0;
    if (root["scrobbles"]["@attr"]["accepted"].get_int64().get(accepted) == simdjson::SUCCESS)
        return accepted > 0 ? ReportResult::delivered : ReportResult::rejected;
    std::string_view accepted_text;
    if (root["scrobbles"]["@attr"]["accepted"].get_string().get(accepted_text) == simdjson::SUCCESS)
        return accepted_text == "1" ? ReportResult::delivered : ReportResult::rejected;
    return ReportResult::retry;
}

}
