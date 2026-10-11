#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "controllers/dynamic_feed_loader.h"
#include "core/tidal/client.h"

#include <memory>

namespace slidal {

class ExploreController {
public:
    ExploreController(tidal::TidalClient &client, CoverLoader &covers,
                      slint::ComponentHandle<MainWindow> window);

    void open();
    void clear();

private:
    [[nodiscard]] bool has_modules() const;
    void publish(std::shared_ptr<slint::Model<HomeModuleRef>> modules);
    void fail(slint::SharedString error);

    DynamicFeedLoader feed_;
    slint::ComponentHandle<MainWindow> window_;
};

} // namespace slidal
