#pragma once

#include <simdjson.h>

#include <optional>
#include <string>
#include <vector>

namespace slidal::tidal
{

struct Credit {
    std::string name;
    std::string role;
    std::string artist_id;
};

struct TrackCredits {
    std::string id;
    std::string title;
    int disc{0};
    int number{0};
    std::vector<Credit> credits;
    std::string next_cursor;
};

struct CreditsPage {
    std::vector<TrackCredits> tracks;
    std::string next_cursor;
};

[[nodiscard]] std::optional<TrackCredits> parse_track_credits(simdjson::dom::element root);
[[nodiscard]] std::optional<CreditsPage> parse_album_credits(simdjson::dom::element root);

}
