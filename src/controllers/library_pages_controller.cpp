#include "library_pages_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <utility>

namespace slidal {

namespace {

constexpr int k_song_cover_size  = 80;
constexpr int k_card_cover_size  = 160;
constexpr int k_card_kind_folder = 4;

std::string to_lower(std::string text)
{
    for (char &character : text)
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    return text;
}

bool matches(const tidal::MediaCard &card, const std::string &needle)
{
    if (needle.empty())
        return true;
    return to_lower(card.title).find(needle) != std::string::npos
        || to_lower(card.subtitle).find(needle) != std::string::npos;
}

std::string track_count_text(int count)
{
    return std::to_string(count) + (count == 1 ? " track" : " tracks");
}

template<typename Fn>
void with_card_global(slint::ComponentHandle<MainWindow> &window, int kind, Fn &&fn)
{
    if (kind == LibraryPagesController::k_kind_albums)
        fn(window->global<LibraryAlbumsView>());
    else if (kind == LibraryPagesController::k_kind_profiles)
        fn(window->global<LibraryProfilesView>());
    else if (kind == LibraryPagesController::k_kind_folder)
        fn(window->global<LibraryFolderView>());
    else
        fn(window->global<LibraryPlaylistsView>());
}

} // namespace

LibraryPagesController::LibraryPagesController(tidal::TidalClient &client,
                                               tidal::FavoritesService &favorites,
                                               CoverLoader &covers,
                                               slint::ComponentHandle<MainWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), window_(std::move(window))
{
}

void LibraryPagesController::open(std::string_view id)
{
    if (id == "library-tracks")
        open_tracks();
    else if (id == "library-albums")
        open_card_view(k_kind_albums, "library-albums");
    else if (id == "library-profiles")
        open_card_view(k_kind_profiles, "library-profiles");
    else if (id == "library-playlists")
        open_playlists();
}

void LibraryPagesController::open_tracks()
{
    window_->global<Navigation>().set_page(slint::SharedString{"library-tracks"});

    ++tracks_generation_;
    tracks_model_ = std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{});

    auto &view = window_->global<LibraryTracksView>();
    view.set_songs(tracks_model_);
    view.set_loading(true);
    view.set_error(slint::SharedString{});

    fetch_tracks_page(tracks_generation_, {});
}

void LibraryPagesController::fetch_tracks_page(std::uint64_t generation, std::string cursor)
{
    tidal::Params params = {
        {"include", "items, items.artists, items.albums, items.albums.coverArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::user_tracks(), std::move(params), tidal::parse_playlist_items,
        [this, generation](tidal::PlaylistItemsPage page)
        {
            if (generation != tracks_generation_)
                return;

            const std::size_t first_row = tracks_model_->row_count();
            for (const auto &track : page.tracks)
                tracks_model_->push_back(to_song(track,
                                                 favorites_.is_favorite(tidal::fav_kind::track,
                                                                        std::to_string(track.id))));
            attach_song_covers(first_row);

            auto &view = window_->global<LibraryTracksView>();
            view.set_loading(false);

            // ponytail: eager sequential pagination; pipeline pages if huge libraries stall
            if (!page.tracks.empty() && !page.next_cursor.empty())
                fetch_tracks_page(generation, std::move(page.next_cursor));
        },
        [this, generation](tidal::Error error)
        {
            if (generation != tracks_generation_)
                return;

            auto &view = window_->global<LibraryTracksView>();
            view.set_loading(false);
            if (tracks_model_->row_count() > 0)
                return;

            view.set_error(error.message.empty() ? slint::SharedString{"Could not load tracks"}
                                                 : slint::SharedString{error.message});
        });
}

void LibraryPagesController::attach_song_covers(std::size_t first_row)
{
    for (std::size_t index = first_row; index < tracks_model_->row_count(); ++index) {
        const Song row = tracks_model_->row_data(index).value();
        const std::string url = tidal::cover_url(row.track.cover_id, k_song_cover_size);
        if (url.empty() || row.cover.size().width > 0)
            continue;

        if (const slint::Image cached = covers_.get(url); cached.size().width > 0) {
            Song updated  = row;
            updated.cover = cached;
            tracks_model_->set_row_data(index, updated);
            continue;
        }

        covers_.when_ready(url,
                           [this, generation = tracks_generation_, index](slint::Image image)
                           {
                               if (generation != tracks_generation_
                                   || index >= tracks_model_->row_count())
                                   return;
                               Song updated = tracks_model_->row_data(index).value();
                               updated.cover = std::move(image);
                               tracks_model_->set_row_data(index, updated);
                           });
    }
}

void LibraryPagesController::open_card_view(int kind, std::string_view page_id)
{
    window_->global<Navigation>().set_page(slint::SharedString{page_id});

    CardView &view = views_[kind];
    ++view.generation;
    with_card_global(window_, kind,
                     [&](auto &global)
                     {
                         view.columns = global.get_columns();
                         view.filter  = std::string{global.get_filter()};
                     });
    reset_cards(kind);

    fetch_cards_page(kind, {}, std::make_shared<std::vector<tidal::MediaCard>>());
}

void LibraryPagesController::fetch_cards_page(
    int kind, std::string cursor, std::shared_ptr<std::vector<tidal::MediaCard>> accumulated)
{
    const bool albums = kind == k_kind_albums;
    tidal::Params params = {
        {"include", albums ? "items, items.coverArt, items.artists" : "items, items.profileArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    const std::uint64_t generation = views_[kind].generation;
    auto parse = albums ? &tidal::parse_collection_albums : &tidal::parse_collection_artists;

    client_.get_json<tidal::MediaCardPage>(
        albums ? tidal::routes::user_albums() : tidal::routes::user_artists(), std::move(params),
        parse,
        [this, kind, generation, accumulated](tidal::MediaCardPage page)
        {
            if (generation != views_[kind].generation)
                return;

            accumulated->insert(accumulated->end(),
                                std::make_move_iterator(page.cards.begin()),
                                std::make_move_iterator(page.cards.end()));

            if (!page.cards.empty() && !page.next_cursor.empty()) {
                fetch_cards_page(kind, std::move(page.next_cursor), std::move(accumulated));
                return;
            }

            views_[kind].all = std::move(*accumulated);
            publish_cards(kind);
        },
        [this, kind, generation, accumulated](tidal::Error error)
        {
            if (generation != views_[kind].generation)
                return;

            if (!accumulated->empty()) {
                views_[kind].all = std::move(*accumulated);
                publish_cards(kind);
                return;
            }

            with_card_global(window_, kind,
                             [&](auto &global)
                             {
                                 global.set_loading(false);
                                 global.set_error(
                                     error.message.empty()
                                         ? slint::SharedString{"Could not load collection"}
                                         : slint::SharedString{error.message});
                             });
        });
}

void LibraryPagesController::open_playlists()
{
    start_snapshot_view(k_kind_playlists, "library-playlists");
}

void LibraryPagesController::open_folder(std::string_view id)
{
    folder_id_ = std::string{id};
    start_snapshot_view(k_kind_folder, "folder");

    window_->global<LibraryFolderView>().set_folder_id(slint::SharedString{folder_id_});
    window_->global<LibraryFolderView>().set_title(slint::SharedString{folder_title(folder_id_)});
}

void LibraryPagesController::refresh_current()
{
    const std::string page{window_->global<Navigation>().get_page()};
    if (page == "library-playlists")
        open_playlists();
    else if (page == "folder")
        open_folder(folder_id_);
}

void LibraryPagesController::start_snapshot_view(int kind, std::string_view page_id)
{
    window_->global<Navigation>().set_page(slint::SharedString{page_id});

    CardView &view = views_[kind];
    ++view.generation;
    with_card_global(window_, kind,
                     [&](auto &global)
                     {
                         view.columns = global.get_columns();
                         view.filter  = std::string{global.get_filter()};
                     });
    reset_cards(kind);

    SnapshotSource source = kind == k_kind_folder
        ? SnapshotSource{tidal::routes::folder_items(folder_id_),
                         {{"sort", "-lastModifiedAt"},
                          {"include", "items.coverArt, items.owners, items.ownerProfiles"}}}
        : SnapshotSource{tidal::routes::user_playlists(),
                         {{"collectionView", "FOLDERS"},
                          {"sort", "-lastModifiedAt"},
                          {"include", "items.coverArt, items.owners, items.ownerProfiles"}}};

    fetch_snapshot_page(kind, std::move(source), {}, std::make_shared<tidal::LibrarySnapshot>());
}

void LibraryPagesController::fetch_snapshot_page(
    int kind, SnapshotSource source, std::string cursor,
    std::shared_ptr<tidal::LibrarySnapshot> accumulated)
{
    tidal::Params params = source.params;
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    const std::uint64_t generation = views_[kind].generation;
    client_.get_json<tidal::LibrarySnapshot>(
        source.route, std::move(params), tidal::parse_library,
        // copy-capture, not move: source.route is also an argument of this call,
        // and moving source first leaves the copied Route with an empty path.
        [this, kind, generation, accumulated, source](tidal::LibrarySnapshot snapshot)
        {
            if (generation != views_[kind].generation)
                return;

            const std::size_t received = snapshot.playlists.size() + snapshot.folders.size();
            accumulated->playlists.insert(accumulated->playlists.end(),
                                          std::make_move_iterator(snapshot.playlists.begin()),
                                          std::make_move_iterator(snapshot.playlists.end()));
            accumulated->folders.insert(accumulated->folders.end(),
                                        std::make_move_iterator(snapshot.folders.begin()),
                                        std::make_move_iterator(snapshot.folders.end()));

            if (received > 0 && !snapshot.next_cursor.empty()) {
                fetch_snapshot_page(kind, source, std::move(snapshot.next_cursor),
                                    std::move(accumulated));
                return;
            }

            apply_snapshot(kind, std::move(*accumulated));
        },
        [this, kind, generation, accumulated](tidal::Error error)
        {
            if (generation != views_[kind].generation)
                return;

            if (!accumulated->playlists.empty() || !accumulated->folders.empty()) {
                apply_snapshot(kind, std::move(*accumulated));
                return;
            }

            with_card_global(window_, kind,
                             [&](auto &global)
                             {
                                 global.set_loading(false);
                                 global.set_error(
                                     error.message.empty()
                                         ? slint::SharedString{"Could not load collection"}
                                         : slint::SharedString{error.message});
                             });
        });
}

void LibraryPagesController::apply_snapshot(int kind, tidal::LibrarySnapshot snapshot)
{
    std::vector<tidal::MediaCard> cards;
    cards.reserve(snapshot.folders.size() + snapshot.playlists.size());
    for (const auto &folder : snapshot.folders) {
        tidal::MediaCard card;
        card.id       = folder.id;
        card.title    = folder.name;
        card.subtitle = std::to_string(folder.number_of_items)
            + (folder.number_of_items == 1 ? " playlist" : " playlists");
        card.kind = k_card_kind_folder;
        cards.push_back(std::move(card));
    }
    for (const auto &playlist : snapshot.playlists) {
        tidal::MediaCard card;
        card.id       = playlist.id;
        card.title    = playlist.title;
        card.subtitle = playlist.owner_name.empty() ? track_count_text(playlist.number_of_items)
                                                    : playlist.owner_name;
        card.cover_id = playlist.cover_id;
        card.kind = 2;
        cards.push_back(std::move(card));
    }

    views_[kind].all = std::move(cards);
    publish_cards(kind);
}

std::string LibraryPagesController::folder_title(const std::string &id) const
{
    const auto folders = window_->global<Library>().get_folders();
    if (!folders)
        return {};

    for (std::size_t index = 0; index < folders->row_count(); ++index) {
        const FolderRef row = folders->row_data(index).value();
        if (std::string_view{row.id} == id)
            return std::string{row.title};
    }
    return {};
}

void LibraryPagesController::publish_cards(int kind)
{
    CardView &view = views_[kind];
    const std::string needle = to_lower(view.filter);

    std::vector<MediaCardRef> rows;
    rows.reserve(view.all.size());
    view.index_by_id.clear();

    for (const auto &card : view.all) {
        if (!matches(card, needle))
            continue;
        view.index_by_id.emplace(card.id, rows.size());
        rows.push_back(MediaCardRef{
            slint::SharedString{card.id},
            slint::SharedString{card.title},
            slint::SharedString{card.subtitle},
            covers_.get(tidal::cover_url(card.cover_id, k_card_cover_size)),
            card.kind,
        });
    }

    view.cards = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(rows));
    schedule_cover_patches(kind);

    std::vector<LibraryGridRow> grid_rows;
    const int count = static_cast<int>(view.cards->row_count());
    const int columns = view.columns < 1 ? 1 : view.columns;
    grid_rows.reserve(static_cast<std::size_t>((count + columns - 1) / columns));
    for (int from = 0; from < count; from += columns)
        grid_rows.push_back(LibraryGridRow{from, std::min(columns, count - from)});

    with_card_global(window_, kind,
                     [&](auto &global)
                     {
                         global.set_cards(view.cards);
                         global.set_rows(
                             std::make_shared<slint::VectorModel<LibraryGridRow>>(
                                 std::move(grid_rows)));
                         global.set_loading(false);
                         global.set_error(slint::SharedString{});
                     });
}

void LibraryPagesController::reset_cards(int kind)
{
    views_[kind].all.clear();
    views_[kind].index_by_id.clear();
    with_card_global(window_, kind,
                     [&](auto &global)
                     {
                         global.set_cards(std::make_shared<slint::VectorModel<MediaCardRef>>(
                             std::vector<MediaCardRef>{}));
                         global.set_rows(std::make_shared<slint::VectorModel<LibraryGridRow>>(
                             std::vector<LibraryGridRow>{}));
                         global.set_loading(true);
                         global.set_error(slint::SharedString{});
                     });
}

void LibraryPagesController::schedule_cover_patches(int kind)
{
    for (const auto &card : views_[kind].all) {
        const std::string url = tidal::cover_url(card.cover_id, k_card_cover_size);
        if (url.empty() || covers_.get(url).size().width > 0)
            continue;

        covers_.when_ready(url,
                           [this, kind, id = card.id](slint::Image image)
                           {
                               CardView &view = views_[kind];
                               const auto found = view.index_by_id.find(id);
                               if (found == view.index_by_id.end() || !view.cards)
                                   return;

                               const std::size_t index = found->second;
                               if (index >= view.cards->row_count())
                                   return;

                               MediaCardRef row = view.cards->row_data(index).value();
                               row.cover = std::move(image);
                               view.cards->set_row_data(index, row);
                           });
    }
}

void LibraryPagesController::set_filter(int kind, std::string text)
{
    views_[kind].filter = std::move(text);
    publish_cards(kind);
}

void LibraryPagesController::set_columns(int kind, int columns)
{
    if (columns < 1)
        columns = 1;
    if (views_[kind].columns == columns)
        return;

    views_[kind].columns = columns;
    publish_cards(kind);
}

void LibraryPagesController::set_track_favorite(int track_id, bool favorite)
{
    if (tracks_model_)
        apply_track_favorite(*tracks_model_, track_id, favorite);
}

void LibraryPagesController::refresh_favorites()
{
    if (tracks_model_)
        seed_track_favorites(*tracks_model_, favorites_);
}

} // namespace slidal
