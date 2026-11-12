#include "library_controller.h"

#include "controllers/song_rows.h"
#include "core/tidal/json.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <memory>
#include <optional>
#include <string_view>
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

std::string collaborator_initials(std::string_view name)
{
    std::string initials;
    bool starts_word = true;
    for (unsigned char character : name) {
        if (!std::isalnum(character)) {
            starts_word = true;
            continue;
        }
        if (!starts_word)
            continue;
        initials.push_back(static_cast<char>(std::toupper(character)));
        starts_word = false;
        if (initials.size() == 2)
            break;
    }
    return initials.empty() ? std::string{"?"} : initials;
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
                && window_->global<Navigation>().get_page() == NavPage::Playlist) {
                auto &view = window_->global<PlaylistView>();
                view.set_is_owned(current_owner_id_ == user_id_);
                view.set_is_collaborator(current_collaborator_ids_.count(user_id_) != 0);
            }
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

            const std::size_t received =
                snapshot.playlists.size() + snapshot.mixes.size() + snapshot.folders.size();
            accumulated->playlists.insert(accumulated->playlists.end(),
                                          std::make_move_iterator(snapshot.playlists.begin()),
                                          std::make_move_iterator(snapshot.playlists.end()));
            accumulated->mixes.insert(accumulated->mixes.end(),
                                      std::make_move_iterator(snapshot.mixes.begin()),
                                      std::make_move_iterator(snapshot.mixes.end()));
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

            if (!accumulated->playlists.empty() || !accumulated->mixes.empty()
                || !accumulated->folders.empty()) {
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
    const std::string id{playlist_id};

    current_owner_id_.clear();
    current_collaborator_ids_.clear();

    auto &view = window_->global<PlaylistView>();
    view.set_collaborator_count(0);
    view.set_is_collaborator(false);
    view.set_collaborators(
        std::make_shared<slint::VectorModel<CollaboratorRef>>(std::vector<CollaboratorRef>{}));
    view.set_collaborator_avatars(
        std::make_shared<slint::VectorModel<CollaboratorRef>>(std::vector<CollaboratorRef>{}));
    view.set_error(slint::SharedString{});

    const auto found = std::find_if(playlists_.begin(), playlists_.end(),
                                    [playlist_id](const tidal::Playlist &playlist)
                                    { return playlist.id == playlist_id; });

    if (found != playlists_.end()) {
        apply_playlist(*found, generation);
    } else {
        view.invoke_clear();
        view.set_playlist_id(slint::SharedString{id});
        view.set_loading(true);
    }

    load_items(id, generation);
    fetch_playlist_detail(id, generation, found != playlists_.end());
}

void LibraryController::fetch_playlist_detail(std::string playlist_id, std::uint64_t generation,
                                              bool has_cached)
{
    client_.get_json<tidal::Playlist>(
        tidal::routes::playlist(playlist_id),
        {{"include", "coverArt,owners,ownerProfiles,collaborators"}},
        tidal::parse_playlist_detail,
        [this, generation](tidal::Playlist playlist)
        {
            if (generation != request_generation_)
                return;

            const auto known = items_modified_at_.find(playlist.id);
            const bool stale = known != items_modified_at_.end()
                               && known->second != playlist.last_modified_at
                               && items_cache_.count(playlist.id) != 0;

            apply_playlist(playlist, generation);

            if (stale)
                reload_items(playlist.id);
            else if (known == items_modified_at_.end())
                items_modified_at_[playlist.id] = playlist.last_modified_at;
        },
        [this, generation, has_cached](tidal::Error error)
        {
            if (generation != request_generation_ || has_cached)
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

    if (playlist.collaborators_visible) {
        current_collaborator_ids_.clear();
        for (const auto &collaborator : playlist.collaborators)
            current_collaborator_ids_.insert(collaborator.id);
        view.set_collaborator_count(static_cast<int>(playlist.collaborators.size()));

        std::vector<CollaboratorRef> people;
        std::vector<CollaboratorRef> avatars;
        people.reserve(playlist.collaborators.size() + 1);
        if (!playlist.owner_id.empty() || !owner.empty()) {
            people.push_back(CollaboratorRef{
                slint::SharedString{playlist.owner_id},
                slint::SharedString{owner},
                slint::SharedString{collaborator_initials(owner)},
                true,
                !user_id_.empty() && playlist.owner_id == user_id_,
            });
        }
        for (const auto &collaborator : playlist.collaborators) {
            const std::string name = collaborator.username.empty() ? "Collaborator"
                                                                   : collaborator.username;
            CollaboratorRef person{
                slint::SharedString{collaborator.id},
                slint::SharedString{name},
                slint::SharedString{collaborator_initials(name)},
                false,
                !user_id_.empty() && collaborator.id == user_id_,
            };
            if (avatars.size() < 4)
                avatars.push_back(person);
            people.push_back(std::move(person));
        }
        view.set_collaborators(
            std::make_shared<slint::VectorModel<CollaboratorRef>>(std::move(people)));
        view.set_collaborator_avatars(
            std::make_shared<slint::VectorModel<CollaboratorRef>>(std::move(avatars)));
    }

    view.set_is_owned(!user_id_.empty() && current_owner_id_ == user_id_);
    view.set_is_collaborator(!user_id_.empty()
                             && current_collaborator_ids_.count(user_id_) != 0);
    view.set_is_public(playlist.access_type == "PUBLIC");
    view.set_is_favorite(favorites_.is_favorite(tidal::fav_kind::playlist, playlist.id));

    const std::string url = tidal::cover_url(playlist.cover, 640);
    view.set_cover_url(slint::SharedString{url});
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

void LibraryController::remove_song(const std::string &playlist_id, const std::string &item_id)
{
    const auto cached = items_cache_.find(playlist_id);
    if (cached == items_cache_.end()) {
        reload_items(playlist_id);
        return;
    }

    auto &songs = cached->second;
    songs.erase(std::remove_if(songs.begin(), songs.end(),
                               [&item_id](const Song &song)
                               { return std::string_view(song.item_id) == item_id; }),
                songs.end());

    if (std::string_view(window_->global<PlaylistView>().get_playlist_id()) != playlist_id)
        return;

    playlist_songs_ = songs_model(songs);
    seed_track_favorites(*playlist_songs_, favorites_);
    publish_playlist_songs();
    attach_covers(playlist_songs_, 0, request_generation_);

    int duration = 0;
    for (const auto &song : songs)
        duration += song.track.duration;
    window_->global<PlaylistView>().set_duration_seconds(duration);
    items_modified_at_.erase(playlist_id);
}

void LibraryController::reload_items(const std::string &playlist_id)
{
    items_cache_.erase(playlist_id);
    items_modified_at_.erase(playlist_id);
    if (std::string_view(window_->global<PlaylistView>().get_playlist_id()) != playlist_id)
        return;

    const std::uint64_t generation = ++request_generation_;
    load_items(playlist_id, generation);
    fetch_playlist_detail(playlist_id, generation, true);
}

void LibraryController::with_songs(const std::string &playlist_id,
                                   std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready)
{
    if (const auto cached = items_cache_.find(playlist_id); cached != items_cache_.end()) {
        on_ready(songs_model(cached->second));
        return;
    }

    const std::uint64_t generation = ++card_songs_generation_;
    fetch_card_songs(playlist_id, generation, {}, std::make_shared<std::vector<Song>>(),
                     std::move(on_ready));
}

void LibraryController::fetch_card_songs(
    const std::string &playlist_id, std::uint64_t generation, std::string cursor,
    std::shared_ptr<std::vector<Song>> accumulated,
    std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready)
{
    tidal::Params params = {
        {"include", "items, items.artists, items.albums, items.albums.coverArt, items.thumbnailArt"},
    };
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<tidal::PlaylistItemsPage>(
        tidal::routes::playlist_items(playlist_id), std::move(params), tidal::parse_playlist_items,
        [this, playlist_id, generation, accumulated, on_ready](tidal::PlaylistItemsPage page)
        {
            if (generation != card_songs_generation_)
                return;

            for (const auto &track : page.tracks) {
                const tidal::fav_kind fav = track.is_video ? tidal::fav_kind::video
                                                           : tidal::fav_kind::track;
                accumulated->push_back(
                    to_song(track, favorites_.is_favorite(fav, std::to_string(track.id))));
            }

            if (!page.tracks.empty() && !page.next_cursor.empty()) {
                fetch_card_songs(playlist_id, generation, std::move(page.next_cursor),
                                 accumulated, std::move(on_ready));
                return;
            }

            items_cache_.insert_or_assign(playlist_id, *accumulated);
            on_ready(std::make_shared<slint::VectorModel<Song>>(*accumulated));
        },
        [this, on_ready](tidal::Error)
        {
            window_->global<Notifier>().invoke_show(
                slint::SharedString{"Could not load playlist"});
            on_ready(std::make_shared<slint::VectorModel<Song>>(std::vector<Song>{}));
        });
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
        {"include",
         "items, items.artists, items.albums, items.albums.coverArt, items.thumbnailArt"},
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
                const tidal::fav_kind fav = track.is_video ? tidal::fav_kind::video
                                                           : tidal::fav_kind::track;
                Song song = to_song(track,
                                    favorites_.is_favorite(fav, std::to_string(track.id)));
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
    items_modified_at_.clear();
    playlists_.clear();
    user_id_.clear();
    current_owner_id_.clear();
    current_collaborator_ids_.clear();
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

slint::Image LibraryController::playlist_cover(const std::string &playlist_id) const
{
    const auto found = std::find_if(playlists_.begin(), playlists_.end(),
                                    [&](const tidal::Playlist &playlist)
                                    { return playlist.id == playlist_id; });
    if (found == playlists_.end())
        return slint::Image{};
    return covers_.get(tidal::cover_url(found->cover, 160));
}

void LibraryController::update_playlist(const tidal::Playlist &playlist)
{
    auto &view = window_->global<PlaylistView>();
    if (std::string_view(view.get_playlist_id()) == playlist.id) {
        view.set_title(slint::SharedString{playlist.title});
        view.set_description(slint::SharedString{playlist.description});
        view.set_is_public(playlist.access_type == "PUBLIC");
    }
    refresh();
}

void LibraryController::set_track_favorite(int track_id, bool favorite)
{
    if (playlist_songs_)
        apply_track_favorite(*playlist_songs_, track_id, favorite);
}

void LibraryController::set_video_favorite(int track_id, bool favorite)
{
    if (playlist_songs_)
        apply_track_favorite(*playlist_songs_, track_id, favorite, true);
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
