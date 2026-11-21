#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace slidal
{

class AlbumController
{
  public:
    AlbumController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                    CoverLoader &covers, slint::ComponentHandle<AppWindow> window);

    void open(std::string_view album_id);
    void clear();
    void set_track_favorite(int track_id, bool favorite);
    void set_album_favorite(const std::string &album_id, bool favorite);
    void refresh_favorites(tidal::fav_kind kind);

  private:
    void apply_detail(tidal::AlbumDetail detail, std::uint64_t generation);
    void fetch_tracks_page(const std::string &album_id, std::uint64_t generation, std::string cursor,
                           std::shared_ptr<slint::VectorModel<Song>> model);
    void load_shelves(std::uint64_t generation, const tidal::Album &album,
                      const std::vector<tidal::TrackArtist> &artists);
    void load_more_albums(const std::string &artist_id, std::uint64_t generation, std::string cursor,
                          std::size_t page,
                          std::shared_ptr<std::vector<tidal::MediaCard>> accumulated);
    void apply_more_albums(std::vector<tidal::MediaCard> cards, std::uint64_t generation);
    std::shared_ptr<slint::VectorModel<MediaCardRef>>
    build_cards(std::span<const tidal::MediaCard> cards, std::uint64_t generation);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    slint::ComponentHandle<AppWindow> window_;
    std::uint64_t generation_{0};
};

} // namespace slidal
