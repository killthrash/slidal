#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/models.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace slidal
{

// Loads the account's personal mixes ("My Mix 1..8", "My Daily Discovery",
// "My New Arrivals") as home-page grid modules. Mixes are playlists; opening
// one routes through MediaKind::Mix -> NavEntry::Radio "m:{id}".
class PersonalMixesLoader
{
  public:
    PersonalMixesLoader(tidal::TidalClient &client, CoverLoader &covers);

    void load(std::function<void()> on_ready);
    void clear();

    [[nodiscard]] std::shared_ptr<slint::Model<HomeModuleRef>> modules() const;

  private:
    struct Fetch {
        std::uint64_t generation{0};
        std::size_t pending{0};
        bool hydrating{false};
        bool id_lists_failed{false};
        std::function<void()> on_ready;
    };

    void fetch_mix_ids(const std::shared_ptr<Fetch> &fetch);
    void hydrate_mixes(const std::shared_ptr<Fetch> &fetch, std::vector<std::string> ids);
    void settle(const std::shared_ptr<Fetch> &fetch);
    void build_modules();

    tidal::TidalClient &client_;
    CoverLoader &covers_;
    std::uint64_t generation_{0};
    std::vector<std::string> daily_ids_;
    std::vector<std::string> fresh_ids_;
    std::vector<tidal::Playlist> mixes_;
    std::shared_ptr<slint::Model<HomeModuleRef>> modules_;
};

} // namespace slidal
