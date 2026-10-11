#include "uploads_controller.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace slidal {

namespace {

constexpr std::string_view k_uploads_page_type = "HOME_UPLOADS";
constexpr std::string_view k_uploads_nav_id    = "uploads";

std::shared_ptr<slint::VectorModel<HomeModuleRef>> no_modules()
{
    return std::make_shared<slint::VectorModel<HomeModuleRef>>(std::vector<HomeModuleRef>{});
}

} // namespace

UploadsController::UploadsController(tidal::TidalClient &client, CoverLoader &covers,
                                     slint::ComponentHandle<MainWindow> window)
    : feed_(client, covers, std::string{k_uploads_page_type}), window_(std::move(window))
{
}

void UploadsController::open()
{
    window_->global<Navigation>().set_page(slint::SharedString{k_uploads_nav_id});

    auto &view = window_->global<UploadsView>();
    view.set_error(slint::SharedString{});
    view.set_loading(!has_modules());

    feed_.load([this](std::shared_ptr<slint::Model<HomeModuleRef>> modules)
               { publish(std::move(modules)); },
               [this](slint::SharedString error) { fail(std::move(error)); });
}

void UploadsController::clear()
{
    auto &view = window_->global<UploadsView>();
    view.set_modules(no_modules());
    view.set_loading(false);
    view.set_error(slint::SharedString{});
}

bool UploadsController::has_modules() const
{
    const auto modules = window_->global<UploadsView>().get_modules();
    return modules && modules->row_count() > 0;
}

void UploadsController::publish(std::shared_ptr<slint::Model<HomeModuleRef>> modules)
{
    auto &view = window_->global<UploadsView>();
    view.set_modules(std::move(modules));
    view.set_loading(false);
    view.set_error(slint::SharedString{});
}

void UploadsController::fail(slint::SharedString error)
{
    auto &view = window_->global<UploadsView>();
    view.set_loading(false);
    if (has_modules())
        return;

    view.set_error(std::move(error));
}

} // namespace slidal
