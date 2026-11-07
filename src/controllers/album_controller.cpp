#include "album_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <format>
#include <iterator>
#include <memory>
#include <unordered_set>
#include <utility>

namespace slidal {

namespace {

constexpr int k_album_cover_size = 640;
constexpr int k_card_cover_size  = 160;
constexpr std::size_t k_shelf_cap       = 25;
constexpr std::size_t k_album_pages_cap = 10;

std::string normalized(std::string text)
{
    std::string result;
    result.reserve(text.size());
    for (char character : text) {
        const auto byte = static_cast<unsigned char>(character);
        if (std::isalnum(byte))
            result.push_back(static_cast<char>(std::tolower(byte)));
    }
    return result;
}

std::string title_base_raw(std::string_view title)
{
    std::string base;
    for (std::size_t index = 0; index < title.size(); ++index) {
        const char character = title[index];
        if (character == '(' || character == '[')
            break;
        if (character == ' ' && index + 2 < title.size() && title[index + 1] == '-' &&
            title[index + 2] == ' ')
            break;
        base.push_back(character);
    }
    while (!base.empty() && base.back() == ' ')
        base.pop_back();
    return base;
}

std::string title_base(std::string_view title)
{
    return normalized(title_base_raw(title));
}

std::string unreleased_label(const std::string &release_date)
{
    if (release_date.size() != 10)
        return {};
    int year  = 0;
    int month = 0;
    int day   = 0;
    if (std::sscanf(release_date.c_str(), "%d-%d-%d", &year, &month, &day) != 3)
        return {};
    const std::chrono::year_month_day released{
        std::chrono::year{year}, std::chrono::month{static_cast<unsigned>(month)},
        std::chrono::day{static_cast<unsigned>(day)}};
    if (!released.ok())
        return {};
    const std::chrono::year_month_day today{std::chrono::floor<std::chrono::days>(
        local_time_or_utc(std::chrono::floor<std::chrono::seconds>(
            std::chrono::system_clock::now())))};
    if (released <= today)
        return {};
    return "Out " + format_ymd(released);
}

} // namespace

AlbumController::AlbumController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                 CoverLoader &covers, slint::ComponentHandle<AppWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), window_(std::move(window))
{
}

void AlbumController::open(std::string_view album_id)
{
    const std::uint64_t generation = ++generation_;
    auto &view = window_->global<AlbumView>();
    window_->global<Navigation>().set_page(NavPage::Album);

    view.invoke_clear();
    view.set_album_id(slint::SharedString{album_id});
    view.set_share_url(slint::SharedString{"https://tidal.com/album/" + std::string(album_id)});
    view.set_loading(true);

    tidal::Params params = {
        {"include", "items,items.artists,items.albums,artists,coverArt,providers"},
    };

    client_.get_json<tidal::AlbumDetail>(
        tidal::routes::album(album_id), std::move(params), tidal::parse_album_detail,
        [this, generation](tidal::AlbumDetail detail)
        {
            if (generation != generation_)
                return;
            apply_detail(std::move(detail), generation);
        },
        [this, generation](tidal::Error error)
        {
            if (generation != generation_)
                return;
            auto &view = window_->global<AlbumView>();
            view.set_loading(false);
            view.set_error(error.message.empty() ? slint::SharedString{"Could not load album"}
                                                 : slint::SharedString{error.message});
            view.set_versions_loading(false);
            view.set_more_albums_loading(false);
            view.set_related_artists_loading(false);
            view.set_related_albums_loading(false);
        });
}

void AlbumController::clear()
{
    ++generation_;
    auto &view = window_->global<AlbumView>();
    view.invoke_clear();
    view.set_loading(false);
    view.set_error(slint::SharedString{});
    view.set_album_id(slint::SharedString{});
    view.set_share_url(slint::SharedString{});
}

void AlbumController::apply_detail(tidal::AlbumDetail detail, std::uint64_t generation)
{
    auto &view = window_->global<AlbumView>();

    int total_duration = detail.album.duration;
    if (total_duration <= 0)
        for (const auto &track : detail.tracks)
            total_duration += track.duration;

    const int track_count = detail.album.number_of_items > 0
                                ? detail.album.number_of_items
                                : static_cast<int>(detail.tracks.size());

    view.set_title(slint::SharedString{detail.album.title});
    view.set_version(slint::SharedString{detail.album.version});
    view.set_album_type(slint::SharedString{detail.album.album_type});
    view.set_track_count(track_count);
    view.set_duration_seconds(total_duration);
    view.set_disc_count(detail.album.number_of_volumes);
    view.set_release_date(slint::SharedString{detail.album.release_date});
    view.set_unreleased_label(slint::SharedString{unreleased_label(detail.album.release_date)});
    view.set_copyright(slint::SharedString{detail.album.copyright});
    view.set_label(slint::SharedString{detail.label});
    view.set_is_favorite(favorites_.is_favorite(tidal::fav_kind::album, detail.album.id));

    std::vector<ArtistRef> artists;
    artists.reserve(detail.artists.size());
    for (const auto &artist : detail.artists)
        artists.push_back(to_artist_ref(artist));
    view.set_artists(std::make_shared<slint::VectorModel<ArtistRef>>(std::move(artists)));

    const std::string url = tidal::cover_url(detail.album.cover, k_album_cover_size);
    view.set_cover(covers_.get(url));
    if (!url.empty() && covers_.get(url).size().width == 0) {
        covers_.when_ready(url,
                           [this, generation](slint::Image image)
                           {
                               if (generation == generation_)
                                   window_->global<AlbumView>().set_cover(std::move(image));
                           });
    }

    std::vector<Song> songs;
    songs.reserve(detail.tracks.size());
    for (const auto &track : detail.tracks)
        songs.push_back(to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                              std::to_string(track.id))));
    auto songs_model = std::make_shared<slint::VectorModel<Song>>(std::move(songs));
    view.set_songs(songs_model);
    view.set_loading(false);
    view.set_error(slint::SharedString{});

    if (!detail.next_cursor.empty()) {
        const std::string album_id = detail.album.id;
        std::string cursor         = std::move(detail.next_cursor);
        fetch_tracks_page(album_id, generation, std::move(cursor), std::move(songs_model));
    }

    view.set_versions_loading(true);
    view.set_more_albums_loading(true);
    view.set_related_artists_loading(true);
    view.set_related_albums_loading(true);

    load_shelves(generation, detail.album, detail.artists);
}

void AlbumController::fetch_tracks_page(const std::string &album_id, std::uint64_t generation,
                                        std::string cursor,
                                        std::shared_ptr<slint::VectorModel<Song>> model)
{
    tidal::Params params = {
        {"include", "items,items.artists,items.albums,items.albums.coverArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::album_items(album_id), std::move(params), tidal::parse_playlist_items,
        [this, album_id, generation, model](tidal::PlaylistItemsPage page)
        {
            if (generation != generation_)
                return;

            int current_disc = 1;
            if (model->row_count() > 0)
                if (const auto last = model->row_data(model->row_count() - 1))
                    current_disc = last->track.disc_number;

            for (const auto &track : page.tracks) {
                Song song = to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                                  std::to_string(track.id)));
                song.track.disc_start = track.disc_number != current_disc;
                current_disc          = track.disc_number;
                model->push_back(std::move(song));
            }

            if (!page.tracks.empty() && !page.next_cursor.empty())
                fetch_tracks_page(album_id, generation, std::move(page.next_cursor), model);
        },
        [](tidal::Error) {});
}

void AlbumController::load_shelves(std::uint64_t generation, const tidal::Album &album,
                                   const std::vector<tidal::TrackArtist> &artists)
{
    if (!album.id.empty()) {
        client_.get_json<std::vector<tidal::MediaCard>>(
            tidal::routes::album_similar(album.id),
            {{"include", "similarAlbums.coverArt,similarAlbums.artists"}},
            tidal::parse_similar_albums,
            [this, generation](std::vector<tidal::MediaCard> cards)
            {
                if (generation != generation_)
                    return;
                auto &view = window_->global<AlbumView>();
                view.set_related_albums(build_cards(std::move(cards), generation));
                view.set_related_albums_loading(false);
            },
            [this, generation](tidal::Error)
            {
                if (generation != generation_)
                    return;
                window_->global<AlbumView>().set_related_albums_loading(false);
            });
    }

    if (artists.empty()) {
        auto &view = window_->global<AlbumView>();
        view.set_more_albums_loading(false);
        view.set_related_artists_loading(false);
        view.set_versions_loading(false);
        return;
    }

    const std::string artist_id = std::to_string(artists.front().id);

    load_more_albums(artist_id, generation, {}, 1,
                     std::make_shared<std::vector<tidal::MediaCard>>());

    client_.get_json<std::vector<tidal::MediaCard>>(
        tidal::routes::artist_similar(artist_id), {{"include", "similarArtists.profileArt"}},
        tidal::parse_similar_artists,
        [this, generation](std::vector<tidal::MediaCard> cards)
        {
            if (generation != generation_)
                return;
            auto &view = window_->global<AlbumView>();
            view.set_related_artists(build_cards(std::move(cards), generation));
            view.set_related_artists_loading(false);
        },
        [this, generation](tidal::Error)
        {
            if (generation != generation_)
                return;
            window_->global<AlbumView>().set_related_artists_loading(false);
        });

    const std::string album_id    = album.id;
    const std::string query       = title_base_raw(album.title);
    const std::string wanted_base = title_base(album.title);
    const int primary_artist      = artists.front().id;

    tidal::Params search = {
        {"filter[query]", query.empty() ? album.title : query},
        {"include", "albums.coverArt,albums.artists"},
    };

    client_.get_json<std::vector<tidal::MediaCard>>(
        tidal::routes::search_results(), std::move(search), tidal::parse_search_albums,
        [this, generation, album_id, wanted_base, primary_artist](std::vector<tidal::MediaCard> cards)
        {
            if (generation != generation_)
                return;

            std::vector<tidal::MediaCard> versions;
            for (auto &card : cards) {
                if (card.id == album_id)
                    continue;
                if (primary_artist != 0 && card.artist_id != 0 && card.artist_id != primary_artist)
                    continue;
                if (title_base(card.title) != wanted_base)
                    continue;
                versions.push_back(std::move(card));
            }
            auto &view = window_->global<AlbumView>();
            view.set_other_versions(build_cards(std::move(versions), generation));
            view.set_versions_loading(false);
        },
        [this, generation](tidal::Error)
        {
            if (generation != generation_)
                return;
            window_->global<AlbumView>().set_versions_loading(false);
        });
}

void AlbumController::load_more_albums(const std::string &artist_id, std::uint64_t generation,
                                       std::string cursor, std::size_t page,
                                       std::shared_ptr<std::vector<tidal::MediaCard>> accumulated)
{
    tidal::Params params = {{"include", "albums.coverArt,albums.artists"}};
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::MediaCardPage>(
        tidal::routes::artist_albums(artist_id), std::move(params), tidal::parse_artist_albums_page,
        [this, artist_id, generation, page, accumulated](tidal::MediaCardPage result)
        {
            if (generation != generation_)
                return;

            accumulated->insert(accumulated->end(),
                                std::make_move_iterator(result.cards.begin()),
                                std::make_move_iterator(result.cards.end()));

            if (!result.next_cursor.empty() && page < k_album_pages_cap) {
                load_more_albums(artist_id, generation, std::move(result.next_cursor), page + 1,
                                 accumulated);
                return;
            }

            apply_more_albums(std::move(*accumulated), generation);
        },
        [this, generation, accumulated](tidal::Error)
        {
            if (generation != generation_)
                return;
            apply_more_albums(std::move(*accumulated), generation);
        });
}

void AlbumController::apply_more_albums(std::vector<tidal::MediaCard> cards,
                                        std::uint64_t generation)
{
    std::vector<tidal::MediaCard> unique;
    std::unordered_set<std::string> seen;
    for (auto &card : cards) {
        if (seen.insert(card.title + "|" + card.album_type).second)
            unique.push_back(std::move(card));
    }

    auto &view = window_->global<AlbumView>();
    view.set_more_albums(build_cards(std::move(unique), generation));
    view.set_more_albums_loading(false);
}

std::shared_ptr<slint::VectorModel<MediaCardRef>>
AlbumController::build_cards(std::vector<tidal::MediaCard> cards, std::uint64_t generation)
{
    if (cards.size() > k_shelf_cap)
        cards.resize(k_shelf_cap);

    std::vector<MediaCardRef> rows;
    rows.reserve(cards.size());
    for (const auto &card : cards) {
        MediaCardRef row;
        row.id       = slint::SharedString{card.id};
        row.title    = slint::SharedString{card.title};
        row.subtitle = slint::SharedString{card.subtitle};
        row.kind     = to_media_kind(card.kind);
        rows.push_back(std::move(row));
    }

    auto model = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(rows));

    for (std::size_t index = 0; index < cards.size(); ++index) {
        const std::string url = tidal::cover_url(cards[index].cover, k_card_cover_size);
        if (url.empty())
            continue;

        if (const slint::Image cached = covers_.get(url); cached.size().width > 0) {
            MediaCardRef row = model->row_data(index).value();
            row.cover        = cached;
            model->set_row_data(index, row);
            continue;
        }

        covers_.when_ready(url,
                           [this, model, index, generation](slint::Image image)
                           {
                               if (generation != generation_)
                                   return;
                               MediaCardRef row = model->row_data(index).value();
                               row.cover        = std::move(image);
                               model->set_row_data(index, row);
                           });
    }

    return model;
}

void AlbumController::set_track_favorite(int track_id, bool favorite)
{
    if (auto model = song_vector_model(window_->global<AlbumView>().get_songs()))
        apply_track_favorite(*model, track_id, favorite);
}

void AlbumController::set_album_favorite(const std::string &album_id, bool favorite)
{
    auto &view = window_->global<AlbumView>();
    if (std::string{view.get_album_id()} == album_id)
        view.set_is_favorite(favorite);
}

void AlbumController::refresh_favorites()
{
    auto &view = window_->global<AlbumView>();
    const std::string album_id{view.get_album_id()};
    if (!album_id.empty())
        view.set_is_favorite(favorites_.is_favorite(tidal::fav_kind::album, album_id));
    if (auto model = song_vector_model(view.get_songs()))
        seed_track_favorites(*model, favorites_);
}

} // namespace slidal
