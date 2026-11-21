#include "card_rows.h"

#include "controllers/cover_loader.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace slidal
{

MediaKind to_media_kind(tidal::MediaCardKind kind)
{
    switch (kind) {
    case tidal::MediaCardKind::album:
        return MediaKind::Album;
    case tidal::MediaCardKind::artist:
        return MediaKind::Artist;
    case tidal::MediaCardKind::playlist:
        return MediaKind::Playlist;
    case tidal::MediaCardKind::mix:
        return MediaKind::Mix;
    case tidal::MediaCardKind::track:
        return MediaKind::Track;
    case tidal::MediaCardKind::folder:
        return MediaKind::Folder;
    case tidal::MediaCardKind::video:
        return MediaKind::Video;
    }
    return MediaKind::None;
}

MediaCardRef to_card_ref(const tidal::MediaCard &card, slint::Image cover)
{
    return {
        slint::SharedString{card.id},
        slint::SharedString{card.title},
        slint::SharedString{card.subtitle},
        std::move(cover),
        to_media_kind(card.kind),
        slint::SharedString{card.owner_id},
    };
}

std::shared_ptr<slint::VectorModel<MediaCardRef>>
build_card_model(CoverLoader &covers, std::span<const tidal::MediaCard> cards,
                 std::function<bool()> is_current)
{
    std::vector<MediaCardRef> rows;
    rows.reserve(cards.size());
    for (const auto &card : cards)
        rows.push_back(to_card_ref(card));

    auto model = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(rows));
    for (std::size_t index = 0; index < cards.size(); ++index) {
        const std::string url = tidal::cover_url(cards[index].cover, k_card_cover_size);
        if (url.empty())
            continue;

        if (auto cached = covers.get(url); cached.size().width > 0) {
            auto row = model->row_data(index).value();
            row.cover = std::move(cached);
            model->set_row_data(index, row);
            continue;
        }

        covers.when_ready(url, [model, index, is_current](slint::Image image) {
            if (is_current && !is_current())
                return;
            auto row = model->row_data(index).value();
            row.cover = std::move(image);
            model->set_row_data(index, row);
        });
    }
    return model;
}

}
