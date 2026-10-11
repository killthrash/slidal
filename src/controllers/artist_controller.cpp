#include "artist_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cstddef>
#include <iomanip>
#include <iterator>
#include <memory>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace slidal {

namespace {

constexpr int k_artist_cover_size = 480;
constexpr int k_card_cover_size   = 160;
constexpr int k_song_cover_size   = 80;
constexpr std::size_t k_top_tracks_cap  = 10;
constexpr std::size_t k_shelf_cap       = 25;
constexpr std::size_t k_album_pages_cap = 10;
constexpr std::size_t k_biography_limit = 300;

std::string compact(double value)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << value;
    std::string text = out.str();
    if (text.size() >= 2 && text.compare(text.size() - 2, 2, ".0") == 0)
        text.erase(text.size() - 2);
    return text;
}

std::string fan_count_text(int count)
{
    if (count <= 0)
        return {};
    const std::string noun = count == 1 ? " fan" : " fans";
    if (count < 1000)
        return std::to_string(count) + noun;
    if (count < 1000000)
        return compact(count / 1000.0) + "K" + noun;
    return compact(count / 1000000.0) + "M" + noun;
}

std::string shortened_biography(std::string_view text, bool &expandable)
{
    expandable = text.size() > k_biography_limit;
    if (!expandable)
        return std::string{text};

    std::size_t cut = k_biography_limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
        --cut;

    std::string preview{text.substr(0, cut)};
    while (!preview.empty() &&
           (preview.back() == ' ' || preview.back() == '\n' || preview.back() == '\r'))
        preview.pop_back();
    return preview + "…";
}

std::shared_ptr<slint::VectorModel<MediaCardRef>> empty_cards()
{
    return std::make_shared<slint::VectorModel<MediaCardRef>>(std::vector<MediaCardRef>{});
}

} // namespace

ArtistController::ArtistController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                   CoverLoader &covers, slint::ComponentHandle<MainWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), window_(std::move(window))
{
}

void ArtistController::open(std::string_view artist_id)
{
    const std::uint64_t generation = ++generation_;
    auto &view = window_->global<ArtistView>();
    window_->global<Navigation>().set_page(slint::SharedString{"artist"});

    view.set_artist_id(slint::SharedString{artist_id});
    view.set_loading(true);
    view.set_error(slint::SharedString{});
    view.set_name(slint::SharedString{});
    view.set_fan_count_text(slint::SharedString{});
    view.set_biography(slint::SharedString{});
    view.set_biography_short(slint::SharedString{});
    view.set_biography_expandable(false);
    view.set_portrait(slint::Image{});
    view.set_is_following(
        favorites_.is_favorite(tidal::fav_kind::artist, std::string{artist_id}));
    view.set_share_url(slint::SharedString{"https://listen.tidal.com/artist/" +
                                           std::string{artist_id}});
    view.set_top_tracks(std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{}));
    view.set_albums(empty_cards());
    view.set_eps_singles(empty_cards());
    view.set_similar_artists(empty_cards());

    tidal::Params params = {
        {"include", "biography,profileArt"},
    };

    client_.get_json<tidal::ArtistDetail>(
        tidal::routes::artist(artist_id), std::move(params), tidal::parse_artist_detail,
        [this, generation](tidal::ArtistDetail detail)
        {
            if (generation != generation_)
                return;
            apply_detail(std::move(detail), generation);
        },
        [this, generation](tidal::Error error)
        {
            if (generation != generation_)
                return;
            auto &view = window_->global<ArtistView>();
            view.set_loading(false);
            view.set_error(error.message.empty() ? slint::SharedString{"Could not load artist"}
                                                 : slint::SharedString{error.message});
        });
}

void ArtistController::apply_detail(tidal::ArtistDetail detail, std::uint64_t generation)
{
    auto &view = window_->global<ArtistView>();

    view.set_name(slint::SharedString{detail.artist.name});
    view.set_fan_count_text(slint::SharedString{fan_count_text(detail.artist.number_of_followers)});

    bool biography_expandable = false;
    const std::string preview = shortened_biography(detail.biography, biography_expandable);
    view.set_biography(slint::SharedString{detail.biography});
    view.set_biography_short(slint::SharedString{preview});
    view.set_biography_expandable(biography_expandable);

    const std::string url = tidal::cover_url(detail.artist.cover_id, k_artist_cover_size);
    view.set_portrait(covers_.get(url));
    if (!url.empty() && covers_.get(url).size().width == 0) {
        covers_.when_ready(url,
                           [this, generation](slint::Image image)
                           {
                               if (generation == generation_)
                                   window_->global<ArtistView>().set_portrait(std::move(image));
                           });
    }

    view.set_loading(false);
    view.set_error(slint::SharedString{});

    const std::string artist_id = detail.artist.id;
    load_top_tracks(artist_id, generation);
    load_albums(artist_id, generation);
    load_similar(artist_id, generation);
}

void ArtistController::open_top_tracks(std::string_view artist_id)
{
    const std::uint64_t generation = ++top_tracks_generation_;
    auto &view = window_->global<ArtistTopTracksView>();
    window_->global<Navigation>().set_page(slint::SharedString{"artist-top-tracks"});

    view.set_artist_id(slint::SharedString{artist_id});
    view.set_artist_name(window_->global<ArtistView>().get_name());
    view.set_loading(true);
    view.set_error(slint::SharedString{});
    auto model = std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{});
    view.set_songs(model);

    fetch_top_tracks_page(std::string{artist_id}, generation, {}, model,
                          std::make_shared<std::vector<Song>>());
}

void ArtistController::fetch_top_tracks_page(const std::string &artist_id,
                                             std::uint64_t generation, std::string cursor,
                                             std::shared_ptr<slint::VectorModel<Song>> model,
                                             std::shared_ptr<std::vector<Song>> accumulated)
{
    tidal::Params params = {
        {"collapseBy", "FINGERPRINT"},
        {"include", "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::artist_tracks(artist_id), std::move(params), tidal::parse_playlist_items,
        [this, artist_id, generation, model, accumulated](tidal::PlaylistItemsPage page)
        {
            if (generation != top_tracks_generation_)
                return;

            const std::size_t first_row = model->row_count();
            for (const auto &track : page.tracks) {
                Song song = to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                                  std::to_string(track.id)));
                model->push_back(song);
                accumulated->push_back(std::move(song));
            }
            attach_covers(model, first_row);

            auto &view = window_->global<ArtistTopTracksView>();
            view.set_loading(false);

            if (!page.tracks.empty() && !page.next_cursor.empty())
                fetch_top_tracks_page(artist_id, generation, std::move(page.next_cursor), model,
                                      accumulated);
        },
        [this, generation, accumulated](tidal::Error error)
        {
            if (generation != top_tracks_generation_)
                return;

            auto &view = window_->global<ArtistTopTracksView>();
            view.set_loading(false);
            if (!accumulated->empty())
                return;

            view.set_error(error.message.empty() ? slint::SharedString{"Could not load top tracks"}
                                                 : slint::SharedString{error.message});
        });
}

void ArtistController::load_top_tracks(const std::string &artist_id, std::uint64_t generation)
{
    tidal::Params params = {
        {"collapseBy", "FINGERPRINT"},
        {"include", "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt"},
    };

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::artist_tracks(artist_id), std::move(params), tidal::parse_playlist_items,
        [this, generation](tidal::PlaylistItemsPage page)
        {
            if (generation != generation_)
                return;

            if (page.tracks.size() > k_top_tracks_cap)
                page.tracks.resize(k_top_tracks_cap);

            window_->global<ArtistView>().set_top_tracks(build_songs(std::move(page.tracks)));
        },
        [this, generation](tidal::Error)
        {
            if (generation != generation_)
                return;
        });
}

void ArtistController::load_albums(const std::string &artist_id, std::uint64_t generation)
{
    load_albums_page(artist_id, generation, {}, 1,
                     std::make_shared<std::vector<tidal::MediaCard>>());
}

void ArtistController::load_albums_page(const std::string &artist_id, std::uint64_t generation,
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
                load_albums_page(artist_id, generation, std::move(result.next_cursor), page + 1,
                                 accumulated);
                return;
            }

            apply_albums(std::move(*accumulated), artist_id, generation);
        },
        [this, artist_id, generation, accumulated](tidal::Error)
        {
            if (generation != generation_)
                return;
            apply_albums(std::move(*accumulated), artist_id, generation);
        });
}

void ArtistController::apply_albums(std::vector<tidal::MediaCard> cards,
                                    const std::string &artist_id, std::uint64_t generation)
{
    std::vector<tidal::MediaCard> albums;
    std::vector<tidal::MediaCard> eps;
    std::unordered_set<std::string> seen;

    for (auto &card : cards) {
        if (card.artist_id != 0 && std::to_string(card.artist_id) != artist_id)
            continue;
        if (!seen.insert(card.title + "|" + card.album_type).second)
            continue;
        if (card.album_type == "EP" || card.album_type == "SINGLE")
            eps.push_back(std::move(card));
        else
            albums.push_back(std::move(card));
    }

    auto &view = window_->global<ArtistView>();
    view.set_albums(build_cards(std::move(albums), generation));
    view.set_eps_singles(build_cards(std::move(eps), generation));
}

void ArtistController::load_similar(const std::string &artist_id, std::uint64_t generation)
{
    client_.get_json<std::vector<tidal::MediaCard>>(
        tidal::routes::artist_similar(artist_id), {{"include", "similarArtists.profileArt"}},
        tidal::parse_similar_artists,
        [this, generation](std::vector<tidal::MediaCard> cards)
        {
            if (generation != generation_)
                return;
            window_->global<ArtistView>().set_similar_artists(
                build_cards(std::move(cards), generation));
        },
        [this, generation](tidal::Error)
        {
            if (generation != generation_)
                return;
        });
}

std::shared_ptr<slint::VectorModel<MediaCardRef>>
ArtistController::build_cards(std::vector<tidal::MediaCard> cards, std::uint64_t generation)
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
        row.kind     = card.kind;
        rows.push_back(std::move(row));
    }

    auto model = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(rows));

    for (std::size_t index = 0; index < cards.size(); ++index) {
        const std::string url = tidal::cover_url(cards[index].cover_id, k_card_cover_size);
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

std::shared_ptr<slint::VectorModel<Song>>
ArtistController::build_songs(std::vector<tidal::Track> tracks)
{
    std::vector<Song> songs;
    songs.reserve(tracks.size());
    for (const auto &track : tracks)
        songs.push_back(to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                              std::to_string(track.id))));

    auto model = std::make_shared<slint::VectorModel<Song>>(std::move(songs));
    attach_covers(model, 0);
    return model;
}

void ArtistController::attach_covers(const std::shared_ptr<slint::VectorModel<Song>> &model,
                                     std::size_t first_row)
{
    for (std::size_t index = first_row; index < model->row_count(); ++index) {
        const Song row = model->row_data(index).value();
        const std::string url = tidal::cover_url(row.track.cover_id, k_song_cover_size);
        if (url.empty() || row.cover.size().width > 0)
            continue;

        if (const slint::Image cached = covers_.get(url); cached.size().width > 0) {
            Song updated  = row;
            updated.cover = cached;
            model->set_row_data(index, updated);
            continue;
        }

        covers_.when_ready(url,
                           [model, index](slint::Image image)
                           {
                               Song updated  = model->row_data(index).value();
                               updated.cover = std::move(image);
                               model->set_row_data(index, updated);
                           });
    }
}

void ArtistController::set_track_favorite(int track_id, bool favorite)
{
    if (auto model = song_vector_model(window_->global<ArtistView>().get_top_tracks()))
        apply_track_favorite(*model, track_id, favorite);
    if (auto model = song_vector_model(window_->global<ArtistTopTracksView>().get_songs()))
        apply_track_favorite(*model, track_id, favorite);
}

void ArtistController::set_following(const std::string &artist_id, bool following)
{
    auto &view = window_->global<ArtistView>();
    if (std::string{view.get_artist_id()} == artist_id)
        view.set_is_following(following);
}

void ArtistController::refresh_favorites()
{
    auto &view = window_->global<ArtistView>();
    const std::string artist_id{view.get_artist_id()};
    if (!artist_id.empty())
        view.set_is_following(favorites_.is_favorite(tidal::fav_kind::artist, artist_id));
    if (auto model = song_vector_model(view.get_top_tracks()))
        seed_track_favorites(*model, favorites_);
    if (auto model = song_vector_model(window_->global<ArtistTopTracksView>().get_songs()))
        seed_track_favorites(*model, favorites_);
}

} // namespace slidal
