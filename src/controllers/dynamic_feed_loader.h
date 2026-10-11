#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "core/tidal/client.h"
#include "core/tidal/models.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace slidal {

class DynamicFeedLoader {
public:
    using ModulesReady = std::function<void(std::shared_ptr<slint::Model<HomeModuleRef>>)>;
    using Failed       = std::function<void(slint::SharedString)>;

    DynamicFeedLoader(tidal::TidalClient &client, CoverLoader &covers, std::string page_type);

    void load(ModulesReady on_ready, Failed on_error);

private:
    struct Load {
        std::uint64_t generation{0};
        std::vector<tidal::DynamicModule> modules;
        std::size_t pending{0};
        ModulesReady on_ready;
        Failed on_error;
    };

    void fetch_page(const std::shared_ptr<Load> &load);
    void fetch_missing_items(const std::shared_ptr<Load> &load);
    void settle(const std::shared_ptr<Load> &load);
    [[nodiscard]] std::shared_ptr<slint::VectorModel<HomeModuleRef>>
    build_modules(const std::vector<tidal::DynamicModule> &modules, std::uint64_t generation);

    tidal::TidalClient &client_;
    CoverLoader &covers_;
    std::string page_type_;
    std::string refresh_seed_;
    std::string user_id_;
    std::uint64_t generation_{0};
};

} // namespace slidal
