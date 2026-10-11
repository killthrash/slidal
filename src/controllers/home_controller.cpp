#include "home_controller.h"

#include <string>
#include <utility>
#include <vector>

namespace slidal {

namespace {

constexpr std::string_view k_home_page_type = "HOME_STATIC";

std::shared_ptr<slint::VectorModel<HomeModuleRef>> no_modules()
{
    return std::make_shared<slint::VectorModel<HomeModuleRef>>(std::vector<HomeModuleRef>{});
}

} // namespace

HomeController::HomeController(tidal::TidalClient &client, CoverLoader &covers,
                               slint::ComponentHandle<MainWindow> window)
    : feed_(client, covers, std::string{k_home_page_type}), window_(std::move(window))
{
}

void HomeController::open()
{
    window_->global<Navigation>().set_page(slint::SharedString{"home"});

    auto &view = window_->global<HomeView>();
    view.set_error(slint::SharedString{});
    if (has_modules())
        view.set_loading(false);
    else
        view.set_loading(true);

    feed_.load([this](std::shared_ptr<slint::Model<HomeModuleRef>> modules)
               { publish(std::move(modules)); },
               [this](slint::SharedString error) { fail(std::move(error)); });
}

void HomeController::clear()
{
    auto &view = window_->global<HomeView>();
    view.set_modules(no_modules());
    view.set_loading(false);
    view.set_error(slint::SharedString{});
}

bool HomeController::has_modules() const
{
    const auto modules = window_->global<HomeView>().get_modules();
    return modules && modules->row_count() > 0;
}

void HomeController::publish(std::shared_ptr<slint::Model<HomeModuleRef>> modules)
{
    auto &view = window_->global<HomeView>();
    view.set_modules(std::move(modules));
    view.set_loading(false);
    view.set_error(slint::SharedString{});
}

void HomeController::fail(slint::SharedString error)
{
    auto &view = window_->global<HomeView>();
    view.set_loading(false);
    if (has_modules())
        return;

    view.set_error(std::move(error));
}

} // namespace slidal
