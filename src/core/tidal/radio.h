#pragma once

#include "client.h"
#include "models.h"

#include <functional>
#include <string>
#include <vector>

namespace slidal::tidal {

// Resolves the radio mix playlist for a track or artist seed. Track seeds
// without a generated TRACK_MIX fall back to the seed artist's ARTIST_MIX.
void fetch_radio_mix(TidalClient &client, bool artist_seed, const std::string &seed_id,
                     int fallback_artist_id,
                     std::function<void(const std::string &mix_id)> on_mix_id,
                     std::function<void(const Error &)> on_error);

// Resolves the radio mix and loads its items.
void fetch_radio_tracks(TidalClient &client, bool artist_seed, const std::string &seed_id,
                        int fallback_artist_id,
                        std::function<void(std::vector<Track>)> on_tracks,
                        std::function<void(const Error &)> on_error);

// Loads one page of a mix's items; follow next_cursor with further calls.
void fetch_radio_page(TidalClient &client, const std::string &mix_id, std::string cursor,
                      std::function<void(PlaylistItemsPage)> on_page,
                      std::function<void(const Error &)> on_error);

} // namespace slidal::tidal
