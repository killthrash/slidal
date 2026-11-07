#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "controllers/song_rows.h"
#include "core/text_collation.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace slidal {

class LibraryController {
public:
    LibraryController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                      CoverLoader &covers, std::shared_ptr<const TextCollator> collator,
                      slint::ComponentHandle<AppWindow> window);

    void refresh();
    void clear();
    void select(std::string_view playlist_id);
    slint::Image playlist_cover(const std::string &playlist_id) const;
    void update_playlist(const tidal::Playlist &playlist);
    void remove_song(const std::string &playlist_id, const std::string &item_id);
    void reload_items(const std::string &playlist_id);
    void with_songs(const std::string &playlist_id,
                    std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready);
    void set_track_favorite(int track_id, bool favorite);
    void set_video_favorite(int track_id, bool favorite);
    void set_playlist_favorite(const std::string &playlist_id, bool favorite);
    void refresh_favorites();
    void sort_tracks(SongSort column, bool ascending);

private:
    void apply(tidal::LibrarySnapshot snapshot);
    void apply_playlist(const tidal::Playlist &playlist, std::uint64_t generation);
    void fetch_playlist_detail(std::string playlist_id, std::uint64_t generation, bool has_cached);
    void fetch_user_id();
    void load_items(std::string playlist_id, std::uint64_t generation);
    void publish_playlist_songs();
    void fetch_library_page(std::uint64_t generation, std::string cursor,
                            std::shared_ptr<tidal::LibrarySnapshot> accumulated);
    void fetch_page(std::string playlist_id, std::uint64_t generation, std::string cursor,
                    std::shared_ptr<slint::VectorModel<Song>> model,
                    std::shared_ptr<std::vector<Song>> accumulated);
    void fetch_card_songs(const std::string &playlist_id, std::uint64_t generation,
                          std::string cursor, std::shared_ptr<std::vector<Song>> accumulated,
                          std::function<void(std::shared_ptr<slint::Model<Song>>)> on_ready);
    void attach_covers(const std::shared_ptr<slint::VectorModel<Song>> &model, std::size_t first_row,
                       std::uint64_t generation);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    std::shared_ptr<const TextCollator> collator_;
    slint::ComponentHandle<AppWindow> window_;
    std::vector<tidal::Playlist> playlists_;
    std::unordered_map<std::string, std::vector<Song>> items_cache_;
    std::unordered_map<std::string, std::int64_t> items_modified_at_;
    std::unordered_set<std::string> current_collaborator_ids_;
    std::string user_id_;
    std::string current_owner_id_;
    std::uint64_t request_generation_{0};
    std::uint64_t card_songs_generation_{0};
    std::uint64_t library_generation_{0};
    std::shared_ptr<SongSortState> playlist_sort_;
    std::shared_ptr<slint::VectorModel<Song>> playlist_songs_;
    std::shared_ptr<slint::SortModel<Song>> playlist_sorted_;
};

} // namespace slidal
