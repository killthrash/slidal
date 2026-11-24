#include "controllers/cover_loader.h"

#include <utility>

namespace slidal
{

CoverLoader::CoverLoader(Dispatcher dispatch, unsigned workers)
    : store_(std::move(dispatch), workers)
{
}

slint::Image CoverLoader::get(std::string_view url) const
{
    const auto found = images_.find(std::string{url});
    if (found == images_.end())
        return {};
    return found->second;
}

void CoverLoader::when_ready(std::string url, std::function<void(slint::Image)> callback)
{
    if (url.empty())
        return;

    if (const auto found = images_.find(url); found != images_.end()) {
        callback(found->second);
        return;
    }

    auto &waiters = pending_[url];
    waiters.push_back(std::move(callback));
    if (waiters.size() > 1)
        return;

    store_.request(url, [this, url](std::string path) { on_ready(url, std::move(path)); });
}

void CoverLoader::when_path_ready(std::string url, std::function<void(std::string)> callback)
{
    if (!url.empty())
        store_.request(std::move(url), std::move(callback));
}

void CoverLoader::on_ready(std::string url, std::string path)
{
    std::vector<std::function<void(slint::Image)>> waiters;
    if (const auto found = pending_.find(url); found != pending_.end()) {
        waiters = std::move(found->second);
        pending_.erase(found);
    }

    if (path.empty())
        return;

    slint::Image image = slint::Image::load_from_path(slint::SharedString{path});
    if (image.size().width == 0)
        return;

    images_.emplace(url, image);
    const slint::Image &cached = images_.at(url);
    for (auto &waiter : waiters)
        waiter(cached);
}

} // namespace slidal
