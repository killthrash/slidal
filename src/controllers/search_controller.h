#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/favorites.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slidal {

class SearchController {
public:
    SearchController(tidal::TidalClient &client, tidal::FavoritesService &favorites,
                     CoverLoader &covers, slint::ComponentHandle<MainWindow> window);

    void request(std::string_view query);
    void open_results(std::string_view query);
    void clear();
    void set_track_favorite(int track_id, bool favorite);
    void refresh_favorites();
    [[nodiscard]] std::optional<tidal::Track> hit_track(std::string_view id) const;

private:
    void apply(tidal::SearchSuggestions suggestions, std::uint64_t generation);
    void apply_main(tidal::SearchResults results, std::uint64_t generation);
    void apply_shelves(tidal::SearchResults results, std::uint64_t generation);
    void set_top_result(tidal::MediaCard card, std::uint64_t generation);
    std::shared_ptr<slint::VectorModel<MediaCardRef>>
    build_hits(std::vector<tidal::MediaCard> cards, std::uint64_t generation);
    std::shared_ptr<slint::VectorModel<MediaCardRef>>
    build_cards(std::vector<tidal::MediaCard> cards, std::uint64_t generation);

    tidal::TidalClient &client_;
    tidal::FavoritesService &favorites_;
    CoverLoader &covers_;
    slint::ComponentHandle<MainWindow> window_;
    std::uint64_t generation_{0};
    std::vector<tidal::Track> hit_tracks_;
};

} // namespace slidal
