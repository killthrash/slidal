#include "library_pages_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <utility>

namespace slidal {

namespace {

constexpr int k_card_cover_size  = 160;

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
void with_card_global(slint::ComponentHandle<AppWindow> &window,
                      LibraryPagesController::ViewKind kind, Fn &&fn)
{
    if (kind == LibraryPagesController::ViewKind::albums)
        fn(window->global<LibraryAlbumsView>());
    else if (kind == LibraryPagesController::ViewKind::profiles)
        fn(window->global<LibraryProfilesView>());
    else if (kind == LibraryPagesController::ViewKind::folder)
        fn(window->global<LibraryFolderView>());
    else
        fn(window->global<LibraryPlaylistsView>());
}

} // namespace

LibraryPagesController::LibraryPagesController(tidal::TidalClient &client,
                                               tidal::FavoritesService &favorites,
                                               CoverLoader &covers,
                                               slint::ComponentHandle<AppWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), window_(std::move(window)),
      tracks_sort_(std::make_shared<SongSortState>())
{
}

void LibraryPagesController::open(LibrarySection section)
{
    switch (section) {
    case LibrarySection::Tracks: open_tracks(); break;
    case LibrarySection::Albums: open_card_view(ViewKind::albums, NavPage::LibraryAlbums); break;
    case LibrarySection::Profiles: open_card_view(ViewKind::profiles, NavPage::LibraryProfiles); break;
    case LibrarySection::Playlists: open_playlists(); break;
    }
}

void LibraryPagesController::open_tracks()
{
    window_->global<Navigation>().set_page(NavPage::LibraryTracks);

    ++tracks_generation_;
    tracks_model_ = std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{});
    tracks_sorted_ = std::make_shared<slint::SortModel<Song>>(tracks_model_,
                                                             song_comparator(tracks_sort_));

    auto &view = window_->global<LibraryTracksView>();
    view.invoke_clear();
    view.set_songs(tracks_sorted_);
    view.set_sort_column(tracks_sort_->column);
    view.set_sort_ascending(tracks_sort_->ascending);
    view.set_loading(true);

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
            for (const auto &track : page.tracks) {
                Song song = to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                                  std::to_string(track.id)));
                song.order = static_cast<int>(tracks_model_->row_count());
                tracks_model_->push_back(std::move(song));
            }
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
        const std::string url{row.track.cover_url};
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

void LibraryPagesController::open_card_view(ViewKind kind, NavPage page)
{
    window_->global<Navigation>().set_page(page);

    CardView &view = view_for(kind);
    ++view.generation;
    reset_cards(kind);

    fetch_cards_page(kind, {}, std::make_shared<std::vector<tidal::MediaCard>>());
}

void LibraryPagesController::fetch_cards_page(
    ViewKind kind, std::string cursor, std::shared_ptr<std::vector<tidal::MediaCard>> accumulated)
{
    const bool albums = kind == ViewKind::albums;
    tidal::Params params = {
        {"include", albums ? "items, items.coverArt, items.artists" : "items, items.profileArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    const std::uint64_t generation = view_for(kind).generation;
    auto parse = albums ? &tidal::parse_collection_albums : &tidal::parse_collection_artists;

    client_.get_json<tidal::MediaCardPage>(
        albums ? tidal::routes::user_albums() : tidal::routes::user_artists(), std::move(params),
        parse,
        [this, kind, generation, accumulated](tidal::MediaCardPage page)
        {
            if (generation != view_for(kind).generation)
                return;

            accumulated->insert(accumulated->end(),
                                std::make_move_iterator(page.cards.begin()),
                                std::make_move_iterator(page.cards.end()));

            if (!page.cards.empty() && !page.next_cursor.empty()) {
                fetch_cards_page(kind, std::move(page.next_cursor), std::move(accumulated));
                return;
            }

            view_for(kind).all = std::move(*accumulated);
            publish_cards(kind);
        },
        [this, kind, generation, accumulated](tidal::Error error)
        {
            if (generation != view_for(kind).generation)
                return;

            if (!accumulated->empty()) {
                view_for(kind).all = std::move(*accumulated);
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
    start_snapshot_view(ViewKind::playlists, NavPage::LibraryPlaylists);
}

void LibraryPagesController::open_folder(std::string_view id)
{
    folder_id_ = std::string{id};
    start_snapshot_view(ViewKind::folder, NavPage::Folder);

    window_->global<LibraryFolderView>().set_folder_id(slint::SharedString{folder_id_});
    window_->global<LibraryFolderView>().set_title(slint::SharedString{folder_title(folder_id_)});
}

void LibraryPagesController::refresh_current()
{
    const NavPage page = window_->global<Navigation>().get_page();
    if (page == NavPage::LibraryPlaylists)
        open_playlists();
    else if (page == NavPage::Folder)
        open_folder(folder_id_);
}

void LibraryPagesController::start_snapshot_view(ViewKind kind, NavPage page)
{
    window_->global<Navigation>().set_page(page);

    CardView &view = view_for(kind);
    ++view.generation;
    reset_cards(kind);

    SnapshotSource source = kind == ViewKind::folder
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
    ViewKind kind, SnapshotSource source, std::string cursor,
    std::shared_ptr<tidal::LibrarySnapshot> accumulated)
{
    tidal::Params params = source.params;
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    const std::uint64_t generation = view_for(kind).generation;
    client_.get_json<tidal::LibrarySnapshot>(
        source.route, std::move(params), tidal::parse_library,
        // copy-capture, not move: source.route is also an argument of this call,
        // and moving source first leaves the copied Route with an empty path.
        [this, kind, generation, accumulated, source](tidal::LibrarySnapshot snapshot)
        {
            if (generation != view_for(kind).generation)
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
            if (generation != view_for(kind).generation)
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

void LibraryPagesController::apply_snapshot(ViewKind kind, tidal::LibrarySnapshot snapshot)
{
    std::vector<tidal::MediaCard> cards;
    cards.reserve(snapshot.folders.size() + snapshot.playlists.size());
    for (const auto &folder : snapshot.folders) {
        tidal::MediaCard card;
        card.id       = folder.id;
        card.title    = folder.name;
        card.subtitle = std::to_string(folder.number_of_items)
            + (folder.number_of_items == 1 ? " playlist" : " playlists");
        card.kind = tidal::MediaCardKind::folder;
        cards.push_back(std::move(card));
    }
    for (const auto &playlist : snapshot.playlists) {
        tidal::MediaCard card;
        card.id       = playlist.id;
        card.title    = playlist.title;
        card.subtitle = playlist.owner_name.empty() ? track_count_text(playlist.number_of_items)
                                                    : playlist.owner_name;
        card.cover = playlist.cover;
        card.kind = tidal::MediaCardKind::playlist;
        cards.push_back(std::move(card));
    }

    view_for(kind).all = std::move(cards);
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

void LibraryPagesController::publish_cards(ViewKind kind)
{
    CardView &view = view_for(kind);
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
            covers_.get(tidal::cover_url(card.cover, k_card_cover_size)),
            to_media_kind(card.kind),
        });
    }

    view.cards = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(rows));
    schedule_cover_patches(kind);

    with_card_global(window_, kind,
                     [&](auto &global)
                     {
                         global.set_cards(view.cards);
                         global.set_loading(false);
                         global.set_error(slint::SharedString{});
                     });
}

void LibraryPagesController::reset_cards(ViewKind kind)
{
    view_for(kind).all.clear();
    view_for(kind).index_by_id.clear();
    view_for(kind).filter.clear();
    with_card_global(window_, kind,
                     [&](auto &global)
                     {
                         global.invoke_clear();
                         global.set_loading(true);
                     });
}

void LibraryPagesController::schedule_cover_patches(ViewKind kind)
{
    for (const auto &card : view_for(kind).all) {
        const std::string url = tidal::cover_url(card.cover, k_card_cover_size);
        if (url.empty() || covers_.get(url).size().width > 0)
            continue;

        covers_.when_ready(url,
                           [this, kind, id = card.id](slint::Image image)
                           {
                               CardView &view = view_for(kind);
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

void LibraryPagesController::set_filter(ViewKind kind, std::string text)
{
    view_for(kind).filter = std::move(text);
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

void LibraryPagesController::sort_tracks(SongSort column, bool ascending)
{
    tracks_sort_->column = column;
    tracks_sort_->ascending = ascending;

    auto &view = window_->global<LibraryTracksView>();
    view.set_sort_column(column);
    view.set_sort_ascending(ascending);

    if (tracks_sorted_)
        tracks_sorted_->reset();
}

} // namespace slidal
