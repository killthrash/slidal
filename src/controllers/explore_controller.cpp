#include "explore_controller.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace slidal {

namespace {

constexpr std::string_view k_explore_page_type = "HOME_FREE";
constexpr std::string_view k_explore_nav_id    = "explore";

std::shared_ptr<slint::VectorModel<HomeModuleRef>> no_modules()
{
    return std::make_shared<slint::VectorModel<HomeModuleRef>>(std::vector<HomeModuleRef>{});
}

} // namespace

ExploreController::ExploreController(tidal::TidalClient &client, CoverLoader &covers,
                                     slint::ComponentHandle<MainWindow> window)
    : feed_(client, covers, std::string{k_explore_page_type}), window_(std::move(window))
{
}

void ExploreController::open()
{
    window_->global<Navigation>().set_page(slint::SharedString{k_explore_nav_id});

    auto &view = window_->global<ExploreView>();
    view.set_error(slint::SharedString{});
    view.set_loading(!has_modules());

    feed_.load([this](std::shared_ptr<slint::Model<HomeModuleRef>> modules)
               { publish(std::move(modules)); },
               [this](slint::SharedString error) { fail(std::move(error)); });
}

bool ExploreController::has_modules() const
{
    const auto modules = window_->global<ExploreView>().get_modules();
    return modules && modules->row_count() > 0;
}

void ExploreController::clear()
{
    auto &view = window_->global<ExploreView>();
    view.set_modules(no_modules());
    view.set_loading(false);
    view.set_error(slint::SharedString{});
}

void ExploreController::publish(std::shared_ptr<slint::Model<HomeModuleRef>> modules)
{
    auto &view = window_->global<ExploreView>();
    view.set_modules(std::move(modules));
    view.set_loading(false);
    view.set_error(slint::SharedString{});
}

void ExploreController::fail(slint::SharedString error)
{
    auto &view = window_->global<ExploreView>();
    view.set_loading(false);
    if (has_modules())
        return;

    view.set_error(std::move(error));
}

} // namespace slidal
