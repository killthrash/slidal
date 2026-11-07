#pragma once

#include "client.h"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace slidal::tidal {

enum class fav_kind { track, video, album, artist, playlist };

class FavoritesService {
public:
    using ChangeListener = std::function<void(fav_kind kind, const std::string &id, bool favorite)>;
    using HydratedListener = std::function<void(fav_kind kind)>;
    using HydrateFailureListener = std::function<void(const Error &)>;
    using DoneListener = std::function<void(std::optional<Error>)>;

    explicit FavoritesService(TidalClient &client);

    void set_on_change(ChangeListener listener);
    void set_on_hydrated(HydratedListener listener);
    void set_on_hydrate_failed(HydrateFailureListener listener);

    void hydrate();
    void clear();

    [[nodiscard]] bool is_favorite(fav_kind kind, std::string_view id) const;

    void toggle(fav_kind kind, std::string id, DoneListener on_done = {});

private:
    struct IdsPage {
        std::unordered_set<std::string> ids;
        std::string next_cursor;
    };

    [[nodiscard]] std::unordered_set<std::string> &set_for(fav_kind kind);
    [[nodiscard]] const std::unordered_set<std::string> &set_for(fav_kind kind) const;
    void pump();
    [[nodiscard]] static std::optional<IdsPage> parse_ids_page(simdjson::dom::element root);

    TidalClient &client_;
    mutable std::mutex mutex_;
    std::unordered_set<std::string> track_ids_;
    std::unordered_set<std::string> video_ids_;
    std::unordered_set<std::string> album_ids_;
    std::unordered_set<std::string> artist_ids_;
    std::unordered_set<std::string> playlist_ids_;
    std::deque<std::pair<fav_kind, std::string>> pending_pages_;
    bool hydrating_{false};
    std::uint64_t hydrate_generation_{0};
    std::set<std::pair<fav_kind, std::string>> in_flight_;
    ChangeListener on_change_;
    HydratedListener on_hydrated_;
    HydrateFailureListener on_hydrate_failed_;
    std::array<std::uint8_t, 5> kind_retries_{};
};

} // namespace slidal::tidal
