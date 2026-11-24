#pragma once

#include "app-window.h"

#include "core/tidal/client.h"
#include "core/tidal/lyrics.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace slidal
{

class LyricsController
{
  public:
    LyricsController(tidal::TidalClient &client, slint::ComponentHandle<AppWindow> window);

    void on_track_changed(int track_id);
    void set_position(std::int64_t position_ms);
    void reset();

  private:
    void fetch(int track_id);
    void apply(tidal::Lyrics lyrics);
    [[nodiscard]] int current_track_id() const;

    tidal::TidalClient &client_;
    slint::ComponentHandle<AppWindow> window_;
    std::shared_ptr<slint::VectorModel<LyricRow>> model_ =
        std::make_shared<slint::VectorModel<LyricRow>>();
    std::unordered_map<int, tidal::Lyrics> cache_;
    std::vector<tidal::LyricLine> lines_;
    std::int64_t active_{-1};
    std::optional<std::int64_t> last_position_;
    std::uint64_t generation_{0};
    int applied_id_{0};
};

} // namespace slidal
