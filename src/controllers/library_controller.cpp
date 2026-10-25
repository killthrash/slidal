#include "library_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/json.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace slidal {

namespace {

std::optional<std::string> parse_user_id(simdjson::dom::element root)
{
    const auto data = tidal::json::field(root, "data");
    if (!data)
        return std::nullopt;
    const std::string id = tidal::json::str(*data, "id");
    if (id.empty())
        return std::nullopt;
    return id;
}

slint::Image load_cover(CoverLoader &covers, const tidal::Playlist &playlist, int size)
{
    return covers.get(tidal::cover_url(playlist.cover, size));
}

std::shared_ptr<slint::VectorModel<Song>> songs_model(std::vector<Song> songs)
{
    return std::make_shared<slint::VectorModel<Song>>(std::move(songs));
}

} // namespace

LibraryController::LibraryController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                                     CoverLoader &covers,
                                     std::shared_ptr<const TextCollator> collator,
                                     slint::ComponentHandle<AppWindow> window)
    : client_(client), favorites_(favorites), covers_(covers), collator_(std::move(collator)),
      window_(std::move(window)), playlist_sort_(std::make_shared<SongSortState>(collator_))
{
}

void LibraryController::refresh()
{
    const std::uint64_t generation = ++library_generation_;

    if (user_id_.empty())
        fetch_user_id();

    auto &library = window_->global<Library>();
    library.set_loading(true);
    library.set_error(slint::SharedString{});

    fetch_library_page(generation, {}, std::make_shared<tidal::LibrarySnapshot>());
}

void LibraryController::fetch_user_id()
{
    client_.get_json<std::string>(
        tidal::routes::me_user(), {}, parse_user_id,
        [this](std::string id)
        {
            user_id_ = std::move(id);
            if (!current_owner_id_.empty()
                && window_->global<Navigation>().get_page() == NavPage::Playlist)
                window_->global<PlaylistView>().set_is_owned(current_owner_id_ == user_id_);
        },
        [](tidal::Error) {});
}

void LibraryController::fetch_library_page(std::uint64_t generation, std::string cursor,
                                           std::shared_ptr<tidal::LibrarySnapshot> accumulated)
{
    tidal::Params params = {
        {"collectionView", "FOLDERS"},
        {"sort", "-lastModifiedAt"},
        {"include", "items.coverArt, items.owners, items.ownerProfiles"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::LibrarySnapshot>(
        tidal::routes::user_playlists(), std::move(params), tidal::parse_library,
        [this, generation, accumulated](tidal::LibrarySnapshot snapshot)
        {
            if (generation != library_generation_)
                return;

            const std::size_t received = snapshot.playlists.size() + snapshot.folders.size();
            accumulated->playlists.insert(accumulated->playlists.end(),
                                          std::make_move_iterator(snapshot.playlists.begin()),
                                          std::make_move_iterator(snapshot.playlists.end()));
            accumulated->folders.insert(accumulated->folders.end(),
                                        std::make_move_iterator(snapshot.folders.begin()),
                                        std::make_move_iterator(snapshot.folders.end()));

            if (received > 0 && !snapshot.next_cursor.empty()) {
                fetch_library_page(generation, std::move(snapshot.next_cursor), accumulated);
                return;
            }

            apply(std::move(*accumulated));
        },
        [this, generation, accumulated](tidal::Error error)
        {
            if (generation != library_generation_)
                return;

            if (!accumulated->playlists.empty() || !accumulated->folders.empty()) {
                apply(std::move(*accumulated));
                return;
            }

            auto &library = window_->global<Library>();
            library.set_loading(false);
            library.set_error(error.message.empty()
                                  ? slint::SharedString{"Could not load playlists"}
                                  : slint::SharedString{error.message});
        });
}

void LibraryController::apply(tidal::LibrarySnapshot snapshot)
{
    playlists_ = std::move(snapshot.playlists);

    std::vector<PlaylistRef> rows;
    rows.reserve(playlists_.size());
    for (const auto &playlist : playlists_) {
        rows.push_back(PlaylistRef{
            slint::SharedString{playlist.id},
            slint::SharedString{playlist.title},
            playlist.number_of_items,
            load_cover(covers_, playlist, 160),
        });
    }

    auto model = std::make_shared<slint::VectorModel<PlaylistRef>>(std::move(rows));

    for (std::size_t index = 0; index < playlists_.size(); ++index) {
        const std::string url = tidal::cover_url(playlists_[index].cover, 160);
        if (url.empty() || load_cover(covers_, playlists_[index], 160).size().width > 0)
            continue;

        covers_.when_ready(url,
                           [model, index](slint::Image image)
                           {
                               PlaylistRef row = model->row_data(index).value();
                               row.cover = std::move(image);
                               model->set_row_data(index, row);
                           });
    }

    std::vector<FolderRef> folders;
    folders.reserve(snapshot.folders.size());
    for (const auto &folder : snapshot.folders) {
        folders.push_back(FolderRef{
            slint::SharedString{folder.id},
            slint::SharedString{folder.name},
            folder.number_of_items,
        });
    }

    auto &library = window_->global<Library>();
    library.set_playlists(model);
    library.set_folders(std::make_shared<slint::VectorModel<FolderRef>>(std::move(folders)));
    library.set_loading(false);
    library.set_error(slint::SharedString{});
}

void LibraryController::select(std::string_view playlist_id)
{
    window_->global<Navigation>().set_page(NavPage::Playlist);
    const std::uint64_t generation = ++request_generation_;

    const auto found = std::find_if(playlists_.begin(), playlists_.end(),
                                    [playlist_id](const tidal::Playlist &playlist)
                                    { return playlist.id == playlist_id; });

    if (found != playlists_.end()) {
        apply_playlist(*found, generation);
        load_items(found->id, generation);
        return;
    }

    auto &view = window_->global<PlaylistView>();
    view.invoke_clear();
    view.set_playlist_id(slint::SharedString{playlist_id});
    view.set_loading(true);

    const std::string id{playlist_id};
    client_.get_json<tidal::Playlist>(
        tidal::routes::playlist(id), {{"include", "coverArt,owners,ownerProfiles"}},
        tidal::parse_playlist_detail,
        [this, generation](tidal::Playlist playlist)
        {
            if (generation != request_generation_)
                return;
            apply_playlist(playlist, generation);
            load_items(playlist.id, generation);
        },
        [this, generation](tidal::Error error)
        {
            if (generation != request_generation_)
                return;
            auto &view = window_->global<PlaylistView>();
            view.set_loading(false);
            view.set_error(error.message.empty() ? slint::SharedString{"Could not load playlist"}
                                                 : slint::SharedString{error.message});
        });
}

void LibraryController::apply_playlist(const tidal::Playlist &playlist, std::uint64_t generation)
{
    auto &view = window_->global<PlaylistView>();

    std::string owner = playlist.owner_name;
    if (owner.empty() && playlist.playlist_type == "EDITORIAL")
        owner = "TIDAL";

    view.set_playlist_id(slint::SharedString{playlist.id});
    view.set_title(slint::SharedString{playlist.title});
    view.set_description(slint::SharedString{playlist.description});
    view.set_owner_name(slint::SharedString{owner});
    view.set_owner_artist_id(playlist.owner_artist_id);
    view.set_share_url(slint::SharedString{playlist.share_url});
    view.set_duration_seconds(playlist.duration);
    current_owner_id_ = playlist.owner_id;
    view.set_is_owned(!user_id_.empty() && current_owner_id_ == user_id_);
    view.set_is_public(playlist.access_type == "PUBLIC");
    view.set_is_favorite(favorites_.is_favorite(tidal::fav_kind::playlist, playlist.id));
    view.set_error(slint::SharedString{});

    const std::string url = tidal::cover_url(playlist.cover, 640);
    view.set_cover(covers_.get(url));
    if (!url.empty() && covers_.get(url).size().width == 0) {
        covers_.when_ready(url,
                           [this, generation](slint::Image image)
                           {
                               if (generation == request_generation_)
                                   window_->global<PlaylistView>().set_cover(std::move(image));
                           });
    }
}

void LibraryController::load_items(std::string playlist_id, std::uint64_t generation)
{
    auto &view = window_->global<PlaylistView>();

    if (const auto cached = items_cache_.find(playlist_id); cached != items_cache_.end()) {
        playlist_sort_->active = true;
        playlist_songs_ = songs_model(cached->second);
        seed_track_favorites(*playlist_songs_, favorites_);
        publish_playlist_songs();
        view.set_loading(false);
        view.set_complete(true);
        attach_covers(playlist_songs_, 0, generation);
        return;
    }

    playlist_sort_->active = false;
    playlist_songs_ = songs_model({});
    publish_playlist_songs();
    view.set_loading(true);
    view.set_complete(false);
    fetch_page(playlist_id, generation, {}, playlist_songs_, std::make_shared<std::vector<Song>>());
}

void LibraryController::publish_playlist_songs()
{
    playlist_sorted_ = std::make_shared<slint::SortModel<Song>>(
        playlist_songs_, song_comparator(playlist_sort_));

    auto &view = window_->global<PlaylistView>();
    view.set_songs(playlist_sorted_);
    view.set_sort_column(playlist_sort_->column);
    view.set_sort_ascending(playlist_sort_->ascending);
}

void LibraryController::fetch_page(std::string playlist_id, std::uint64_t generation,
                                   std::string cursor,
                                   std::shared_ptr<slint::VectorModel<Song>> model,
                                   std::shared_ptr<std::vector<Song>> accumulated)
{
    tidal::Params params = {
        {"include", "items, items.artists, items.albums, items.albums.coverArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::playlist_items(playlist_id), std::move(params), tidal::parse_playlist_items,
        [this, playlist_id, generation, model, accumulated](tidal::PlaylistItemsPage page)
        {
            if (generation != request_generation_)
                return;

            const std::size_t first_row = model->row_count();
            for (const auto &track : page.tracks) {
                Song song = to_song(track, favorites_.is_favorite(tidal::fav_kind::track,
                                                                  std::to_string(track.id)));
                song.order = static_cast<int>(model->row_count());
                model->push_back(song);
                accumulated->push_back(std::move(song));
            }
            attach_covers(model, first_row, generation);

            auto &view = window_->global<PlaylistView>();
            view.set_loading(false);

            if (!page.tracks.empty() && !page.next_cursor.empty()) {
                fetch_page(playlist_id, generation, std::move(page.next_cursor), model, accumulated);
                return;
            }

            playlist_sort_->active = true;
            if (playlist_sorted_)
                playlist_sorted_->reset();
            view.set_complete(true);
            items_cache_.insert_or_assign(playlist_id, std::move(*accumulated));
        },
        [this, generation, accumulated](tidal::Error error)
        {
            if (generation != request_generation_)
                return;

            auto &view = window_->global<PlaylistView>();
            view.set_loading(false);
            view.set_complete(true);
            playlist_sort_->active = true;
            if (playlist_sorted_)
                playlist_sorted_->reset();
            if (!accumulated->empty())
                return;

            view.set_error(error.message.empty() ? slint::SharedString{"Could not load playlist"}
                                                 : slint::SharedString{error.message});
        });
}

void LibraryController::attach_covers(const std::shared_ptr<slint::VectorModel<Song>> &model,
                                     std::size_t first_row, std::uint64_t generation)
{
    for (std::size_t index = first_row; index < model->row_count(); ++index) {
        const Song row = model->row_data(index).value();
        const std::string url{row.track.cover_url};
        if (url.empty() || row.cover.size().width > 0)
            continue;

        if (const slint::Image cached = covers_.get(url); cached.size().width > 0) {
            Song updated  = row;
            updated.cover = cached;
            model->set_row_data(index, updated);
            continue;
        }

        covers_.when_ready(url,
                           [this, model, index, generation](slint::Image image)
                           {
                               if (generation != request_generation_)
                                   return;
                               Song updated  = model->row_data(index).value();
                               updated.cover = std::move(image);
                               model->set_row_data(index, updated);
                           });
    }
}

void LibraryController::clear()
{
    ++request_generation_;
    ++library_generation_;
    items_cache_.clear();
    playlists_.clear();
    user_id_.clear();
    current_owner_id_.clear();
    *playlist_sort_ = SongSortState{collator_};
    playlist_songs_.reset();
    playlist_sorted_.reset();

    auto &library = window_->global<Library>();
    library.set_playlists(
        std::make_shared<slint::VectorModel<PlaylistRef>>(std::vector<PlaylistRef>{}));
    library.set_folders(
        std::make_shared<slint::VectorModel<FolderRef>>(std::vector<FolderRef>{}));
    library.set_loading(false);
    library.set_error(slint::SharedString{});

    auto &view = window_->global<PlaylistView>();
    view.invoke_clear();
    view.set_sort_column(SongSort::None);
    view.set_sort_ascending(true);
}

void LibraryController::update_playlist(const tidal::Playlist &playlist)
{
    apply_playlist(playlist, request_generation_);
    refresh();
}

void LibraryController::set_track_favorite(int track_id, bool favorite)
{
    if (playlist_songs_)
        apply_track_favorite(*playlist_songs_, track_id, favorite);
}

void LibraryController::set_playlist_favorite(const std::string &playlist_id, bool favorite)
{
    auto &view = window_->global<PlaylistView>();
    if (std::string{view.get_playlist_id()} == playlist_id)
        view.set_is_favorite(favorite);
}

void LibraryController::refresh_favorites()
{
    if (playlist_songs_)
        seed_track_favorites(*playlist_songs_, favorites_);

    const std::string playlist_id{window_->global<PlaylistView>().get_playlist_id()};
    if (!playlist_id.empty())
        window_->global<PlaylistView>().set_is_favorite(
            favorites_.is_favorite(tidal::fav_kind::playlist, playlist_id));
}

void LibraryController::sort_tracks(SongSort column, bool ascending)
{
    playlist_sort_->column = column;
    playlist_sort_->ascending = ascending;

    auto &view = window_->global<PlaylistView>();
    view.set_sort_column(column);
    view.set_sort_ascending(ascending);

    if (playlist_sorted_)
        playlist_sorted_->reset();
}

} // namespace slidal
