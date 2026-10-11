#include "dynamic_feed_loader.h"

#include "controllers/song_rows.h"
#include "core/tidal/routes.h"

#include <algorithm>
#include <cstddef>
#include <random>
#include <string>
#include <utility>

namespace slidal {

namespace {

constexpr std::string_view k_free_page_type = "HOME_FREE";
constexpr int k_card_cover_size             = 160;
constexpr int k_row_cover_size              = 80;
constexpr int k_card_kind_track             = 3;

constexpr std::string_view k_page_include =
    "modules.items,modules.items.coverArt,modules.items.artists,"
    "modules.items.albums,modules.items.albums.coverArt,modules.items.profileArt";

constexpr std::string_view k_module_include =
    "items.coverArt,items.artists,items.albums,items.albums.coverArt,items.profileArt";

tidal::Params device_params()
{
    return {
        {"deviceType", "DESKTOP"},
        {"systemType", "DESKTOP"},
        {"clientVersion", std::string{tidal::config::client_version}},
        {"locale", "en-US"},
    };
}

enum class CoverTarget { card, entry, track };

struct PendingCover {
    std::size_t module{0};
    std::size_t index{0};
    CoverTarget target{CoverTarget::card};
    std::string url;
};

MediaCardRef to_card_ref(const tidal::MediaCard &card)
{
    MediaCardRef ref;
    ref.id       = slint::SharedString{card.id};
    ref.title    = slint::SharedString{card.title};
    ref.subtitle = slint::SharedString{card.subtitle};
    ref.kind     = card.kind;
    return ref;
}

std::string joined_artists(const std::vector<tidal::TrackArtist> &artists)
{
    std::string names;
    for (const auto &artist : artists) {
        if (artist.name.empty())
            continue;
        if (!names.empty())
            names += ", ";
        names += artist.name;
    }
    return names;
}

std::string track_title(const tidal::Track &track)
{
    return track.version.empty() ? track.title : track.title + " (" + track.version + ")";
}

slint::SharedString message_or(tidal::Error error, std::string_view fallback)
{
    return slint::SharedString{error.message.empty() ? std::string{fallback} : error.message};
}

std::string session_refresh_seed()
{
    static const unsigned seed = std::random_device{}();
    return std::to_string(seed);
}

void patch_cover(slint::VectorModel<HomeModuleRef> &model, const PendingCover &task,
                 slint::Image image)
{
    if (task.module >= model.row_count())
        return;

    HomeModuleRef module = model.row_data(task.module).value();

    if (task.target == CoverTarget::card) {
        auto cards = std::static_pointer_cast<slint::VectorModel<MediaCardRef>>(module.cards);
        if (!cards || task.index >= cards->row_count())
            return;
        MediaCardRef card = cards->row_data(task.index).value();
        card.cover        = std::move(image);
        cards->set_row_data(task.index, card);
    } else if (task.target == CoverTarget::entry) {
        auto entries = std::static_pointer_cast<slint::VectorModel<HomeRowRef>>(module.rows);
        if (!entries || task.index >= entries->row_count())
            return;
        HomeRowRef entry = entries->row_data(task.index).value();
        entry.cover       = std::move(image);
        entries->set_row_data(task.index, entry);
    } else {
        auto tracks = std::static_pointer_cast<slint::VectorModel<Song>>(module.tracks);
        if (!tracks || task.index >= tracks->row_count())
            return;
        Song song  = tracks->row_data(task.index).value();
        song.cover = std::move(image);
        tracks->set_row_data(task.index, song);
    }

    model.set_row_data(task.module, module);
}

} // namespace

DynamicFeedLoader::DynamicFeedLoader(tidal::TidalClient &client, CoverLoader &covers,
                                     std::string page_type)
    : client_(client), covers_(covers), page_type_(std::move(page_type)),
      refresh_seed_(session_refresh_seed())
{
}

void DynamicFeedLoader::load(ModulesReady on_ready, Failed on_error)
{
    auto load  = std::make_shared<Load>();
    load->generation = ++generation_;
    load->on_ready   = std::move(on_ready);
    load->on_error   = std::move(on_error);

    if (page_type_ == k_free_page_type || !user_id_.empty()) {
        fetch_page(load);
        return;
    }

    client_.get_json<std::string>(
        tidal::routes::me_user(), {}, tidal::parse_user_id,
        [this, load](std::string id)
        {
            if (load->generation != generation_)
                return;
            user_id_ = std::move(id);
            fetch_page(load);
        },
        [this, load](tidal::Error error)
        {
            if (load->generation != generation_)
                return;
            load->on_error(message_or(std::move(error), "Could not load home"));
        });
}

void DynamicFeedLoader::fetch_page(const std::shared_ptr<Load> &load)
{
    tidal::Params params = device_params();
    params.emplace_back("filter[pageType]", page_type_);
    params.emplace_back("refreshSeed", refresh_seed_);
    params.emplace_back("include", std::string{k_page_include});
    if (!user_id_.empty())
        params.emplace_back("filter[subject.id]", user_id_);

    client_.get_json<tidal::DynamicPage>(
        tidal::routes::dynamic_pages(), std::move(params), tidal::parse_dynamic_page,
        [this, load](tidal::DynamicPage page)
        {
            if (load->generation != generation_)
                return;
            load->modules = std::move(page.modules);
            fetch_missing_items(load);
        },
        [this, load](tidal::Error error)
        {
            if (load->generation != generation_)
                return;
            load->on_error(message_or(std::move(error), "Could not load home"));
        });
}

void DynamicFeedLoader::fetch_missing_items(const std::shared_ptr<Load> &load)
{
    std::vector<std::string> missing;
    for (const auto &module : load->modules) {
        const bool rendered = module.layout == tidal::DynamicLayout::grid
            || module.layout == tidal::DynamicLayout::list;
        if (rendered && module.items.empty())
            missing.push_back(module.id);
    }

    if (missing.empty()) {
        load->on_ready(build_modules(load->modules, load->generation));
        return;
    }

    load->pending = missing.size();
    for (auto &module_id : missing) {
        tidal::Params params = device_params();
        params.emplace_back("include", std::string{k_module_include});

        client_.get_json<tidal::DynamicModule>(
            tidal::routes::dynamic_module(module_id), std::move(params),
            tidal::parse_dynamic_module,
            [this, load, module_id](tidal::DynamicModule module)
            {
                if (load->generation != generation_)
                    return;
                for (auto &existing : load->modules) {
                    if (existing.id == module_id)
                        existing.items = std::move(module.items);
                }
                settle(load);
            },
            [this, load](tidal::Error)
            {
                if (load->generation != generation_)
                    return;
                settle(load);
            });
    }
}

void DynamicFeedLoader::settle(const std::shared_ptr<Load> &load)
{
    if (load->pending > 0)
        --load->pending;
    if (load->pending > 0)
        return;

    load->on_ready(build_modules(load->modules, load->generation));
}

std::shared_ptr<slint::VectorModel<HomeModuleRef>>
DynamicFeedLoader::build_modules(const std::vector<tidal::DynamicModule> &modules,
                                 std::uint64_t generation)
{
    std::vector<HomeModuleRef> published;
    std::vector<PendingCover> pending;

    for (const auto &module : modules) {
        const bool grid = module.layout == tidal::DynamicLayout::grid;
        const bool list = module.layout == tidal::DynamicLayout::list;
        if ((!grid && !list) || module.items.empty())
            continue;

        const bool has_tracks =
            std::any_of(module.items.begin(), module.items.end(),
                        [](const tidal::DynamicItem &item) { return item.is_track; });

        // A module holding tracks cannot be an artwork rail: tracks have no tile to open,
        // so render the whole module in server order instead.
        const bool as_list = list || has_tracks;

        std::vector<MediaCardRef> cards;
        std::vector<HomeRowRef> entries;
        std::vector<Song> tracks;
        std::vector<PendingCover> local_pending;

        for (const auto &item : module.items) {
            if (item.is_track) {
                HomeRowRef entry;
                entry.kind        = k_card_kind_track;
                entry.is_track    = true;
                entry.id          = slint::SharedString{std::to_string(item.track.id)};
                entry.title       = slint::SharedString{track_title(item.track)};
                entry.subtitle    = slint::SharedString{joined_artists(item.track.artists)};
                entry.duration    = item.track.duration;
                entry.track_index = static_cast<int>(tracks.size());
                entry.song        = to_song(item.track);

                const std::string url = tidal::cover_url(item.track.cover_id, k_row_cover_size);
                local_pending.push_back({0, entries.size(), CoverTarget::entry, url});
                local_pending.push_back({0, tracks.size(), CoverTarget::track, url});

                tracks.push_back(entry.song);
                entries.push_back(std::move(entry));
                continue;
            }

            if (as_list) {
                HomeRowRef entry;
                entry.kind        = item.card.kind;
                entry.is_track    = false;
                entry.id          = slint::SharedString{item.card.id};
                entry.title       = slint::SharedString{item.card.title};
                entry.subtitle    = slint::SharedString{item.card.subtitle};
                entry.duration    = 0;
                entry.track_index = 0;

                local_pending.push_back({0, entries.size(), CoverTarget::entry,
                                         tidal::cover_url(item.card.cover_id, k_row_cover_size)});
                entries.push_back(std::move(entry));
                continue;
            }

            local_pending.push_back({0, cards.size(), CoverTarget::card,
                                     tidal::cover_url(item.card.cover_id, k_card_cover_size)});
            cards.push_back(to_card_ref(item.card));
        }

        if (cards.empty() && entries.empty())
            continue;

        const std::size_t module_index = published.size();
        for (auto &cover : local_pending)
            pending.push_back({module_index, cover.index, cover.target, std::move(cover.url)});

        HomeModuleRef row;
        row.title  = slint::SharedString{module.title};
        row.layout = static_cast<int>(as_list ? tidal::DynamicLayout::list
                                              : tidal::DynamicLayout::grid);
        row.cards  = std::make_shared<slint::VectorModel<MediaCardRef>>(std::move(cards));
        row.rows   = std::make_shared<slint::VectorModel<HomeRowRef>>(std::move(entries));
        row.tracks = std::make_shared<slint::VectorModel<Song>>(std::move(tracks));
        published.push_back(std::move(row));
    }

    auto model = std::make_shared<slint::VectorModel<HomeModuleRef>>(std::move(published));

    for (const auto &cover : pending) {
        if (cover.url.empty())
            continue;

        if (const slint::Image cached = covers_.get(cover.url); cached.size().width > 0) {
            patch_cover(*model, cover, cached);
            continue;
        }

        covers_.when_ready(cover.url,
                           [this, model, cover, generation](slint::Image image)
                           {
                               if (generation != generation_)
                                   return;
                               patch_cover(*model, cover, std::move(image));
                           });
    }

    return model;
}

} // namespace slidal
