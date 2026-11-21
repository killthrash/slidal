#pragma once

#include "app-window.h"
#include "core/tidal/models.h"

#include <functional>
#include <memory>
#include <span>

namespace slidal
{

class CoverLoader;

inline constexpr int k_card_cover_size = 160;

MediaKind to_media_kind(tidal::MediaCardKind kind);
MediaCardRef to_card_ref(const tidal::MediaCard &card, slint::Image cover = {});

void append_card_rows(CoverLoader &covers,
                      const std::shared_ptr<slint::VectorModel<MediaCardRef>> &model,
                      std::span<const tidal::MediaCard> cards,
                      std::function<bool()> is_current = {});

std::shared_ptr<slint::VectorModel<MediaCardRef>>
build_card_model(CoverLoader &covers, std::span<const tidal::MediaCard> cards,
                 std::function<bool()> is_current = {});

}
