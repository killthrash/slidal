#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace slidal {

class ArtistController {
public:
    ArtistController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                     CoverLoader &covers, slint::ComponentHandle<AppWindow> window);

    void open(std::string_view artist_id);
    void clear();
    void open_top_tracks(std::string_view artist_id);
    void set_track_favorite(int track_id, bool favorite);
    void set_following(const std::string &artist_id, bool following);
    void refresh_favorites();

private:
    void apply_detail(tidal::ArtistDetail detail, std::uint64_t generation);
    void load_top_tracks(const std::string &artist_id, std::uint64_t generation);
    void fetch_top_tracks_page(const std::string &artist_id, std::uint64_t generation,
                               std::string cursor,
                               std::shared_ptr<slint::VectorModel<Song>> model,
                               std::shared_ptr<std::vector<Song>> accumulated);
    void load_albums(const std::string &artist_id, std::uint64_t generation);
    void load_albums_page(const std::string &artist_id, std::uint64_t generation, std::string cursor,
                          std::size_t page,
                          std::shared_ptr<std::vector<tidal::MediaCard>> accumulated);
    void apply_albums(std::vector<tidal::MediaCard> cards, const std::string &artist_id,
                      std::uint64_t generation);
    void load_similar(const std::string &artist_id, std::uint64_t generation);

    std::shared_ptr<slint::VectorModel<MediaCardRef>>
    build_cards(std::vector<tidal::MediaCard> cards, std::uint64_t generation);

    std::shared_ptr<slint::VectorModel<Song>> build_songs(std::vector<tidal::Track> tracks);
    void attach_covers(const std::shared_ptr<slint::VectorModel<Song>> &model, std::size_t first_row);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    std::uint64_t generation_{0};
    std::uint64_t top_tracks_generation_{0};
};

} // namespace slidal
