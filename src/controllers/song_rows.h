#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/text_collation.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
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
    case tidal::MediaCardKind::mix: return MediaKind::Mix;
    case tidal::MediaCardKind::track: return MediaKind::Track;
    case tidal::MediaCardKind::folder: return MediaKind::Folder;
    case tidal::MediaCardKind::video: return MediaKind::Video;
    }
    return MediaKind::None;
}

inline void attach_song_covers(CoverLoader &covers,
                               const std::shared_ptr<slint::VectorModel<Song>> &model,
                               std::size_t first_row)
{
    for (std::size_t index = first_row; index < model->row_count(); ++index) {
        const Song row = model->row_data(index).value();
        const std::string url{row.track.cover_url};
        if (url.empty() || row.cover.size().width > 0)
            continue;

        if (const slint::Image cached = covers.get(url); cached.size().width > 0) {
            Song updated  = row;
            updated.cover = cached;
            model->set_row_data(index, updated);
            continue;
        }

        covers.when_ready(url,
                          [model, index](slint::Image image)
                          {
                              if (index >= model->row_count())
                                  return;
                              Song updated = model->row_data(index).value();
                              updated.cover = std::move(image);
                              model->set_row_data(index, updated);
                          });
    }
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

inline std::string format_ymd(const std::chrono::year_month_day &date)
{
    return std::format("{:%b} {}, {:%Y}", date, static_cast<unsigned>(date.day()), date);
}

inline std::string format_added_date(std::int64_t unix_seconds)
{
    const auto local = local_time_or_utc(std::chrono::sys_seconds{std::chrono::seconds{unix_seconds}});
    return format_ymd(std::chrono::year_month_day{std::chrono::floor<std::chrono::days>(local)});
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
    song.track.is_video        = track.is_video;
    song.track.track_number = track.track_number;
    song.track.disc_number  = track.disc_number;
    song.track.disc_start   = track.disc_start;
    song.item_id            = slint::SharedString{track.item_id};
    song.is_favorite        = favorited;
    song.added_at           = static_cast<int>(track.added_at);
    if (track.added_at > 0)
        song.date_added = slint::SharedString{format_added_date(track.added_at)};
    return song;
}

struct SongSortState {
    explicit SongSortState(std::shared_ptr<const TextCollator> collator)
        : collator(std::move(collator))
    {
    }

    SongSort column{SongSort::None};
    bool ascending{true};
    bool active{true};
    std::shared_ptr<const TextCollator> collator;
};

inline slint::SharedString first_artist_name(const Song &song)
{
    if (song.track.artists)
        if (const auto artist = song.track.artists->row_data(0))
            return artist->name;
    return {};
}

inline int compare_added_at(int lhs, int rhs)
{
    return lhs == rhs ? 0 : lhs < rhs ? -1 : 1;
}

inline int compare_duration(int lhs, int rhs)
{
    return lhs == rhs ? 0 : lhs < rhs ? -1 : 1;
}

inline std::function<bool(const Song &, const Song &)>
song_comparator(std::shared_ptr<SongSortState> state)
{
    return [sort = std::move(state)](const Song &lhs, const Song &rhs)
    {
        if (!sort->active)
            return lhs.order < rhs.order;

        int result = 0;
        switch (sort->column) {
        case SongSort::Title:
            result = sort->collator->compare(lhs.track.title, rhs.track.title);
            if (result == 0)
                result = sort->collator->compare(lhs.track.version, rhs.track.version);
            break;
        case SongSort::Artist:
            result = sort->collator->compare(first_artist_name(lhs), first_artist_name(rhs));
            break;
        case SongSort::Album:
            result = sort->collator->compare(lhs.track.album, rhs.track.album);
            break;
        case SongSort::DateAdded:
            result = compare_added_at(lhs.added_at, rhs.added_at);
            break;
        case SongSort::Duration:
            result = compare_duration(lhs.track.duration, rhs.track.duration);
            break;
        case SongSort::None:
            break;
        }
        if (result == 0)
            return lhs.order < rhs.order;
        return sort->ascending ? result < 0 : result > 0;
    };
}

inline std::shared_ptr<slint::VectorModel<Song>>
song_vector_model(std::shared_ptr<slint::Model<Song>> model)
{
    return std::static_pointer_cast<slint::VectorModel<Song>>(std::move(model));
}

inline void apply_track_favorite(slint::VectorModel<Song> &model, int track_id, bool favorite,
                                 bool is_video = false)
{
    for (std::size_t index = 0; index < model.row_count(); ++index) {
        if (const auto row = model.row_data(index);
            row && row->track.id == track_id && row->track.is_video == is_video
            && row->is_favorite != favorite) {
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
            const tidal::fav_kind kind =
                row->track.is_video ? tidal::fav_kind::video : tidal::fav_kind::track;
            const bool favorited =
                favorites.is_favorite(kind, std::to_string(row->track.id));
            if (row->is_favorite != favorited) {
                Song updated = *row;
                updated.is_favorite = favorited;
                model.set_row_data(index, updated);
            }
        }
    }
}

} // namespace slidal
