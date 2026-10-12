#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace slidal {

class LibraryPagesController {
public:
    static constexpr int k_kind_albums    = 0;
    static constexpr int k_kind_profiles  = 1;
    static constexpr int k_kind_playlists = 2;
    static constexpr int k_kind_folder    = 3;

    LibraryPagesController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                           CoverLoader &covers, slint::ComponentHandle<MainWindow> window);

    void open(std::string_view id);
    void open_folder(std::string_view id);
    void refresh_current();
    void set_filter(int kind, std::string text);
    void set_columns(int kind, int columns);
    void set_track_favorite(int track_id, bool favorite);
    void refresh_favorites();

private:
    struct CardView {
        std::vector<tidal::MediaCard> all;
        std::unordered_map<std::string, std::size_t> index_by_id;
        std::string filter;
        int columns{5};
        std::uint64_t generation{0};
        std::shared_ptr<slint::VectorModel<MediaCardRef>> cards;
    };

    struct SnapshotSource {
        tidal::Route route;
        tidal::Params params;
    };

    void open_tracks();
    void fetch_tracks_page(std::uint64_t generation, std::string cursor);
    void attach_song_covers(std::size_t first_row);
    void open_card_view(int kind, std::string_view page_id);
    void fetch_cards_page(int kind, std::string cursor,
                          std::shared_ptr<std::vector<tidal::MediaCard>> accumulated);
    void open_playlists();
    void start_snapshot_view(int kind, std::string_view page_id);
    void fetch_snapshot_page(int kind, SnapshotSource source, std::string cursor,
                             std::shared_ptr<tidal::LibrarySnapshot> accumulated);
    void apply_snapshot(int kind, tidal::LibrarySnapshot snapshot);
    std::string folder_title(const std::string &id) const;
    void publish_cards(int kind);
    void reset_cards(int kind);
    void schedule_cover_patches(int kind);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    slint::ComponentHandle<MainWindow> window_;
    std::array<CardView, 4> views_;
    std::string folder_id_;
    std::uint64_t tracks_generation_{0};
    std::shared_ptr<slint::VectorModel<Song>> tracks_model_;
};

} // namespace slidal
