#include "search_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <cctype>
#include <memory>
#include <utility>

namespace slidal {

namespace {

constexpr int k_card_cover_size = 160;
constexpr std::size_t k_hit_cap   = 6;
constexpr std::size_t k_query_cap = 5;

std::string trimmed(std::string_view text)
{
    std::size_t begin = 0;
    std::size_t end   = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    return std::string{text.substr(begin, end - begin)};
}

std::shared_ptr<slint::VectorModel<slint::SharedString>>
query_model(const std::vector<std::string> &queries)
{
    std::vector<slint::SharedString> rows;
    rows.reserve(queries.size());
    for (const auto &query : queries)
        rows.emplace_back(query);
    return std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(rows));
}

std::shared_ptr<slint::VectorModel<MediaCardRef>> empty_cards()
{
    return std::make_shared<slint::VectorModel<MediaCardRef>>(std::vector<MediaCardRef>{});
}

MediaCardRef card_ref(const tidal::MediaCard &card)
{
    MediaCardRef row;
    row.id       = slint::SharedString{card.id};
    row.title    = slint::SharedString{card.title};
    row.subtitle = slint::SharedString{card.subtitle};
    row.kind     = to_media_kind(card.kind);
    return row;
}

} // namespace

SearchController::SearchController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                   CoverLoader &covers, slint::ComponentHandle<AppWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), window_(std::move(window))
{
}

void SearchController::request(std::string_view query)
{
    const std::string text = trimmed(query);
    auto &view            = window_->global<SearchView>();
    view.set_query(slint::SharedString{text});

    if (text.empty()) {
        clear();
        return;
    }

    const std::uint64_t generation = ++generation_;
    view.set_loading(true);
    view.set_error(slint::SharedString{});

    tidal::Params params = {
        {"filter[query]", text},
        {"collapseBy", "query"},
        {"include",
         "directHits,directHits.coverArt,directHits.profileArt,directHits.artists,"
         "directHits.albums,directHits.albums.coverArt"},
    };

    client_.get_json<tidal::SearchSuggestions>(
        tidal::routes::search_suggestions(), std::move(params), tidal::parse_search_suggestions,
        [this, generation](tidal::SearchSuggestions result)
        {
            if (generation != generation_)
                return;
            apply(std::move(result), generation);
        },
        [this, generation](tidal::Error error)
        {
            if (generation != generation_)
                return;
            auto &view = window_->global<SearchView>();
            view.set_loading(false);
            view.set_error(error.message.empty() ? slint::SharedString{"Search unavailable"}
                                                 : slint::SharedString{error.message});
        });
}

void SearchController::open_results(std::string_view query)
{
    const std::string text         = trimmed(query);
    const std::uint64_t generation = ++generation_;

    auto &view = window_->global<SearchResultsView>();
    window_->global<Navigation>().set_page(NavPage::Search);

    view.set_query(slint::SharedString{text});
    view.set_did_you_mean(slint::SharedString{});
    view.set_top_result(MediaCardRef{});
    view.set_tracks(std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{}));
    view.set_albums(empty_cards());
    view.set_artists(empty_cards());
    view.set_playlists(empty_cards());
    view.set_error(slint::SharedString{});

    if (text.empty()) {
        view.set_loading(false);
        return;
    }

    view.set_loading(true);

    // searchResults rejects include counts over 10; the page needs more, hence the split.
    tidal::Params main_params = {
        {"filter[query]", text},
        {"include",
         "topHits,topHits.coverArt,topHits.profileArt,"
         "tracks,tracks.artists,tracks.albums,tracks.albums.coverArt,"
         "albums,albums.coverArt,albums.artists"},
    };

    client_.get_json<tidal::SearchResults>(
        tidal::routes::search_results(), std::move(main_params), tidal::parse_search_results,
        [this, generation](tidal::SearchResults result)
        {
            if (generation != generation_)
                return;
            apply_main(std::move(result), generation);
        },
        [this, generation](tidal::Error error)
        {
            if (generation != generation_)
                return;
            auto &view = window_->global<SearchResultsView>();
            view.set_loading(false);
            view.set_error(error.message.empty() ? slint::SharedString{"Search unavailable"}
                                                 : slint::SharedString{error.message});
        });

    tidal::Params shelf_params = {
        {"filter[query]", text},
        {"include", "artists,artists.profileArt,playlists,playlists.coverArt"},
    };

    client_.get_json<tidal::SearchResults>(
        tidal::routes::search_results(), std::move(shelf_params), tidal::parse_search_results,
        [this, generation](tidal::SearchResults result)
        {
            if (generation != generation_)
                return;
            apply_shelves(std::move(result), generation);
        },
        [](tidal::Error) {});
}

void SearchController::clear()
{
    ++generation_;
    hit_tracks_.clear();
    auto &view = window_->global<SearchView>();
    view.set_suggestions(query_model({}));
    view.set_hits(std::make_shared<slint::VectorModel<MediaCardRef>>(std::vector<MediaCardRef>{}));
    view.set_loading(false);
    view.set_error(slint::SharedString{});
    view.set_active_index(-1);
    view.set_visible(false);
}

std::optional<tidal::Track> SearchController::hit_track(std::string_view id) const
{
    for (const auto &track : hit_tracks_)
        if (std::to_string(track.id) == id)
            return track;
    return std::nullopt;
}

void SearchController::apply(tidal::SearchSuggestions suggestions, std::uint64_t generation)
{
    auto &view = window_->global<SearchView>();

    if (suggestions.queries.size() > k_query_cap)
        suggestions.queries.resize(k_query_cap);

    const std::size_t query_count = suggestions.queries.size();
    auto hits                     = build_hits(std::move(suggestions.direct_hits), generation);
    const std::size_t hit_count   = hits->row_count();

    hit_tracks_ = std::move(suggestions.direct_tracks);

    view.set_suggestions(query_model(suggestions.queries));
    view.set_hits(std::move(hits));
    view.set_loading(false);
    view.set_error(slint::SharedString{});
    view.set_active_index(query_count + hit_count > 0 ? 0 : -1);
}

void SearchController::apply_main(tidal::SearchResults results, std::uint64_t generation)
{
    auto &view = window_->global<SearchResultsView>();

    std::vector<Song> songs;
    songs.reserve(results.tracks.size());
    for (const auto &track : results.tracks)
        songs.push_back(to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                              std::to_string(track.id))));
    auto song_model = std::make_shared<slint::VectorModel<Song>>(std::move(songs));

    for (std::size_t index = 0; index < results.tracks.size(); ++index) {
        const std::string url = tidal::cover_url(results.tracks[index].cover_id, k_card_cover_size);
        if (url.empty())
            continue;

        if (const slint::Image cached = covers_.get(url); cached.size().width > 0) {
            Song row    = song_model->row_data(index).value();
            row.cover   = cached;
            song_model->set_row_data(index, row);
            continue;
        }

        covers_.when_ready(url,
                           [this, song_model, index, generation](slint::Image image)
                           {
                               if (generation != generation_)
                                   return;
                               Song row  = song_model->row_data(index).value();
                               row.cover = std::move(image);
                               song_model->set_row_data(index, row);
                           });
    }

    view.set_tracks(std::move(song_model));

    view.set_albums(build_cards(std::move(results.albums), generation));
    set_top_result(std::move(results.top_result), generation);

    view.set_did_you_mean(slint::SharedString{results.did_you_mean});
    view.set_loading(false);
    view.set_error(slint::SharedString{});
}

void SearchController::apply_shelves(tidal::SearchResults results, std::uint64_t generation)
{
    auto &view = window_->global<SearchResultsView>();
    view.set_artists(build_cards(std::move(results.artists), generation));
    view.set_playlists(build_cards(std::move(results.playlists), generation));
}

void SearchController::set_top_result(tidal::MediaCard card, std::uint64_t generation)
{
    auto &view = window_->global<SearchResultsView>();

    if (card.id.empty()) {
        view.set_top_result(MediaCardRef{});
        return;
    }

    MediaCardRef row      = card_ref(card);
    const std::string url = tidal::cover_url(card.cover_id, k_card_cover_size);
    if (!url.empty())
        row.cover = covers_.get(url);
    view.set_top_result(row);

    if (!url.empty() && row.cover.size().width == 0) {
        covers_.when_ready(url,
                           [this, generation](slint::Image image)
                           {
                               if (generation != generation_)
                                   return;
                               auto &view = window_->global<SearchResultsView>();
                               MediaCardRef row = view.get_top_result();
                               row.cover        = std::move(image);
                               view.set_top_result(row);
                           });
    }
}

std::shared_ptr<slint::VectorModel<MediaCardRef>>
SearchController::build_hits(std::vector<tidal::MediaCard> cards, std::uint64_t generation)
{
    if (cards.size() > k_hit_cap)
        cards.resize(k_hit_cap);
    return build_cards(std::move(cards), generation);
}

std::shared_ptr<slint::VectorModel<MediaCardRef>>
SearchController::build_cards(std::vector<tidal::MediaCard> cards, std::uint64_t generation)
{
    std::vector<MediaCardRef> rows;
    rows.reserve(cards.size());
    for (const auto &card : cards)
        rows.push_back(card_ref(card));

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

void SearchController::set_track_favorite(int track_id, bool favorite)
{
    if (auto model = song_vector_model(window_->global<SearchResultsView>().get_tracks()))
        apply_track_favorite(*model, track_id, favorite);
}

void SearchController::refresh_favorites()
{
    if (auto model = song_vector_model(window_->global<SearchResultsView>().get_tracks()))
        seed_track_favorites(*model, favorites_);
}

} // namespace slidal
