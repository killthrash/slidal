#pragma once

#include "app-window.h"

#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <vector>

namespace slidal {

inline constexpr int k_song_cover_size = 80;

inline ArtistRef to_artist_ref(const tidal::TrackArtist &artist)
{
    return ArtistRef{artist.id, slint::SharedString{artist.name}};
}

inline MediaKind to_media_kind(tidal::MediaCardKind kind)
{
    switch (kind) {
    case tidal::MediaCardKind::album: return MediaKind::Album;
    case tidal::MediaCardKind::artist: return MediaKind::Artist;
    case tidal::MediaCardKind::playlist: return MediaKind::Playlist;
    case tidal::MediaCardKind::track: return MediaKind::Track;
    case tidal::MediaCardKind::folder: return MediaKind::Folder;
    }
    return MediaKind::None;
}

inline std::chrono::local_time<std::chrono::seconds>
local_time_or_utc(std::chrono::sys_seconds instant)
{
    try {
        return std::chrono::zoned_time{std::chrono::current_zone(), instant}.get_local_time();
    } catch (...) {
        return std::chrono::local_time<std::chrono::seconds>{instant.time_since_epoch()};
    }
}

inline std::string format_added_date(std::int64_t unix_seconds)
{
    const auto local = local_time_or_utc(std::chrono::sys_seconds{std::chrono::seconds{unix_seconds}});
    const std::chrono::year_month_day date{std::chrono::floor<std::chrono::days>(local)};
    return std::format("{:%b} {}, {:%Y}", date, static_cast<unsigned>(date.day()), date);
}

inline Song to_song(const tidal::Track &track, bool favorited = false)
{
    std::vector<ArtistRef> artists;
    artists.reserve(track.artists.size());
    for (const auto &artist : track.artists)
        artists.push_back(to_artist_ref(artist));

    Song song;
    song.track.id           = track.id;
    song.track.title        = slint::SharedString{track.title};
    song.track.version      = slint::SharedString{track.version};
    song.track.artists      = std::make_shared<slint::VectorModel<ArtistRef>>(std::move(artists));
    song.track.album        = slint::SharedString{track.album};
    song.track.album_id     = track.album_id;
    song.track.cover_url    = slint::SharedString{tidal::cover_url(track.cover, k_song_cover_size)};
    song.track.duration     = track.duration;
    song.track.is_explicit     = track.is_explicit;
    song.track.is_dolby_atmos  = track.is_dolby_atmos;
    song.track.is_uploaded     = track.is_uploaded;
    song.track.track_number = track.track_number;
    song.track.disc_number  = track.disc_number;
    song.track.disc_start   = track.disc_start;
    song.is_favorite        = favorited;
    if (track.added_at > 0)
        song.date_added = slint::SharedString{format_added_date(track.added_at)};
    return song;
}

inline std::shared_ptr<slint::VectorModel<Song>>
song_vector_model(std::shared_ptr<slint::Model<Song>> model)
{
    return std::static_pointer_cast<slint::VectorModel<Song>>(std::move(model));
}

inline void apply_track_favorite(slint::VectorModel<Song> &model, int track_id, bool favorite)
{
    for (std::size_t index = 0; index < model.row_count(); ++index) {
        if (const auto row = model.row_data(index);
            row && row->track.id == track_id && row->is_favorite != favorite) {
            Song updated = *row;
            updated.is_favorite = favorite;
            model.set_row_data(index, updated);
        }
    }
}

inline void seed_track_favorites(slint::VectorModel<Song> &model,
                                 const tidal::FavoritesService &favorites)
{
    for (std::size_t index = 0; index < model.row_count(); ++index) {
        if (const auto row = model.row_data(index); row) {
            const bool favorited =
                favorites.is_favorite(tidal::fav_kind::track, std::to_string(row->track.id));
            if (row->is_favorite != favorited) {
                Song updated = *row;
                updated.is_favorite = favorited;
                model.set_row_data(index, updated);
            }
        }
    }
}

} // namespace slidal
