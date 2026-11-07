#include "favorites.h"

#include "json.h"
#include "models.h"
#include "routes.h"

#include <utility>

namespace slidal::tidal {

namespace {

std::string_view type_for(fav_kind kind)
{
    switch (kind) {
    case fav_kind::track: return "tracks";
    case fav_kind::video: return "videos";
    case fav_kind::album: return "albums";
    case fav_kind::artist: return "artists";
    case fav_kind::playlist: return "playlists";
    }
    return "tracks";
}

Route route_for(fav_kind kind)
{
    switch (kind) {
    case fav_kind::track: return routes::user_tracks();
    case fav_kind::video: return routes::user_videos();
    case fav_kind::album: return routes::user_albums();
    case fav_kind::artist: return routes::user_artists();
    case fav_kind::playlist: return routes::user_playlists();
    }
    return routes::user_tracks();
}

std::size_t kind_index(fav_kind kind)
{
    return static_cast<std::size_t>(kind);
}

} // namespace

FavoritesService::FavoritesService(TidalClient &client) : client_(client) {}

void FavoritesService::set_on_change(ChangeListener listener)
{
    on_change_ = std::move(listener);
}

void FavoritesService::set_on_hydrated(HydratedListener listener)
{
    on_hydrated_ = std::move(listener);
}

void FavoritesService::set_on_hydrate_failed(HydrateFailureListener listener)
{
    on_hydrate_failed_ = std::move(listener);
}

void FavoritesService::hydrate()
{
    {
        std::lock_guard lock(mutex_);
        track_ids_.clear();
        video_ids_.clear();
        album_ids_.clear();
        artist_ids_.clear();
        playlist_ids_.clear();
        pending_pages_ = std::deque<std::pair<fav_kind, std::string>>{
            {fav_kind::track, {}}, {fav_kind::video, {}}, {fav_kind::album, {}},
            {fav_kind::artist, {}}, {fav_kind::playlist, {}}};
        hydrating_ = false;
        kind_retries_.fill(0);
        ++hydrate_generation_;
    }
    pump();
}

void FavoritesService::clear()
{
    std::lock_guard lock(mutex_);
    track_ids_.clear();
    video_ids_.clear();
    album_ids_.clear();
    artist_ids_.clear();
    playlist_ids_.clear();
    pending_pages_.clear();
    hydrating_ = false;
    kind_retries_.fill(0);
    ++hydrate_generation_;
    in_flight_.clear();
}

bool FavoritesService::is_favorite(fav_kind kind, std::string_view id) const
{
    std::lock_guard lock(mutex_);
    return set_for(kind).count(std::string{id}) != 0;
}

void FavoritesService::toggle(fav_kind kind, std::string id, DoneListener on_done)
{
    std::unique_lock lock(mutex_);
    const auto key = std::make_pair(kind, id);
    // ponytail: clicks on in-flight ids are dropped; last-wins queue if rapid toggling annoys
    if (!in_flight_.insert(key).second)
        return;

    auto &ids         = set_for(kind);
    const bool existed = ids.count(id) != 0;
    if (existed)
        ids.erase(id);
    else
        ids.insert(id);
    lock.unlock();

    if (on_change_)
        on_change_(kind, id, !existed);

    const auto body = tidal::json::emit([&](tidal::json::Writer &w) {
        w.arr("data", [&](tidal::json::Writer &data) {
            data.obj_item([&](tidal::json::Writer &entry) {
                entry.kv("id", id);
                entry.kv("type", type_for(kind));
            });
        });
    });
    client_.mutate_json<bool>(existed ? http_method::del : http_method::post, route_for(kind), {},
                              body,
                              [](simdjson::dom::element) { return std::optional<bool>{true}; },
                              [this, key, on_done](bool)
                              {
                                  {
                                      std::lock_guard lock(mutex_);
                                      in_flight_.erase(key);
                                  }
                                  if (on_done)
                                      on_done(std::nullopt);
                              },
                              [this, key, kind, id, existed, on_done](Error error) mutable
                              {
                                  {
                                      std::lock_guard lock(mutex_);
                                      auto &ids = set_for(kind);
                                      if (existed)
                                          ids.insert(id);
                                      else
                                          ids.erase(id);
                                      in_flight_.erase(key);
                                  }
                                  if (on_change_)
                                      on_change_(kind, id, existed);
                                  if (on_done)
                                      on_done(std::move(error));
                              });
}

std::unordered_set<std::string> &FavoritesService::set_for(fav_kind kind)
{
    switch (kind) {
    case fav_kind::track: return track_ids_;
    case fav_kind::video: return video_ids_;
    case fav_kind::album: return album_ids_;
    case fav_kind::artist: return artist_ids_;
    case fav_kind::playlist: return playlist_ids_;
    }
    return track_ids_;
}

const std::unordered_set<std::string> &FavoritesService::set_for(fav_kind kind) const
{
    switch (kind) {
    case fav_kind::track: return track_ids_;
    case fav_kind::video: return video_ids_;
    case fav_kind::album: return album_ids_;
    case fav_kind::artist: return artist_ids_;
    case fav_kind::playlist: return playlist_ids_;
    }
    return track_ids_;
}

void FavoritesService::pump()
{
    fav_kind kind{};
    std::string cursor;
    std::uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        if (hydrating_ || pending_pages_.empty())
            return;
        kind       = pending_pages_.front().first;
        cursor     = std::move(pending_pages_.front().second);
        pending_pages_.pop_front();
        hydrating_ = true;
        generation = hydrate_generation_;
    }

    Params params;
    if (!cursor.empty())
        params.emplace_back("page[cursor]", std::move(cursor));

    client_.get_json<IdsPage>(route_for(kind), std::move(params), parse_ids_page,
                              [this, kind, generation](IdsPage page)
                              {
                                  bool more = false;
                                  {
                                      std::lock_guard lock(mutex_);
                                      if (generation != hydrate_generation_)
                                          return;
                                      auto &ids = set_for(kind);
                                      ids.insert(page.ids.begin(), page.ids.end());
                                      more = !page.next_cursor.empty();
                                      if (more)
                                          pending_pages_.emplace_back(kind,
                                                                      std::move(page.next_cursor));
                                      hydrating_ = false;
                                  }
                                  if (!more && on_hydrated_)
                                      on_hydrated_(kind);
                                  pump();
                              },
                              [this, kind, generation](const Error &error)
                              {
                                  bool retry = false;
                                  {
                                      std::lock_guard lock(mutex_);
                                      if (generation != hydrate_generation_)
                                          return;
                                      auto &retries = kind_retries_[kind_index(kind)];
                                      if (retries == 0) {
                                          retries = 1;
                                          retry = true;
                                      }
                                      hydrating_ = false;
                                      if (retry)
                                          pending_pages_.emplace_back(kind, std::string{});
                                  }
                                  if (!retry) {
                                      if (on_hydrate_failed_)
                                          on_hydrate_failed_(error);
                                      if (on_hydrated_)
                                          on_hydrated_(kind);
                                  }
                                  pump();
                              });
}

std::optional<FavoritesService::IdsPage> FavoritesService::parse_ids_page(
    simdjson::dom::element root)
{
    if (!root.is_object())
        return std::nullopt;

    const auto data = json::array(root, "data");
    if (!data)
        return std::nullopt;

    IdsPage page;
    for (const auto &entry : *data) {
        const std::string id = json::str(entry, "id");
        if (!id.empty())
            page.ids.insert(id);
    }
    page.next_cursor = next_page_cursor(root);
    return page;
}

} // namespace slidal::tidal
