#pragma once

#include "app-window.h"

#include "controllers/cover_loader.h"
#include "controllers/dynamic_feed_loader.h"
#include "core/tidal/client.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slidal {

template<typename View>
class FeedController {
public:
    FeedController(tidal::TidalClient &client, CoverLoader &covers,
                   slint::ComponentHandle<AppWindow> window, std::string page_type, NavPage page)
        : feed_(client, covers, std::move(page_type)), window_(std::move(window)), page_(page)
    {
    }

    void open()
    {
        window_->global<Navigation>().set_page(page_);

        auto &view = window_->global<View>();
        view.set_error(slint::SharedString{});
        view.set_loading(!has_modules());

        feed_.load([this](std::shared_ptr<slint::Model<HomeModuleRef>> modules)
                   { publish(std::move(modules)); },
                   [this](slint::SharedString error) { fail(std::move(error)); });
    }

    void clear()
    {
        feed_.clear();
        auto &view = window_->global<View>();
        view.set_modules(no_modules());
        view.set_loading(false);
        view.set_error(slint::SharedString{});
    }

private:
    [[nodiscard]] bool has_modules() const
    {
        const auto modules = window_->global<View>().get_modules();
        return modules && modules->row_count() > 0;
    }

    void publish(std::shared_ptr<slint::Model<HomeModuleRef>> modules)
    {
        auto &view = window_->global<View>();
        view.set_modules(std::move(modules));
        view.set_loading(false);
        view.set_error(slint::SharedString{});
    }

    void fail(slint::SharedString error)
    {
        auto &view = window_->global<View>();
        view.set_loading(false);
        if (has_modules())
            return;
        view.set_error(std::move(error));
    }

    static std::shared_ptr<slint::VectorModel<HomeModuleRef>> no_modules()
    {
        return std::make_shared<slint::VectorModel<HomeModuleRef>>(std::vector<HomeModuleRef>{});
    }

    DynamicFeedLoader feed_;
    slint::ComponentHandle<AppWindow> window_;
    NavPage page_;
};

} // namespace slidal
