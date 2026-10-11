#include "core/image/image_store.h"

#include <cpr/cpr.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

namespace slidal {

namespace {

std::uint64_t fnv1a64(std::string_view value)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char byte : value) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string hex64(std::uint64_t value)
{
    char buffer[17]{};
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

std::string url_extension(std::string_view url)
{
    const auto query = url.find('?');
    if (query != std::string_view::npos)
        url = url.substr(0, query);

    const auto slash          = url.find_last_of('/');
    const std::string_view name = slash == std::string_view::npos ? url : url.substr(slash + 1);
    const auto dot              = name.find_last_of('.');
    if (dot == std::string_view::npos || name.size() - dot > 6)
        return ".jpg";
    return std::string{name.substr(dot)};
}

std::filesystem::path default_cache_dir()
{
    if (const char *base = std::getenv("LOCALAPPDATA"))
        return std::filesystem::path{base} / "slidal" / "covers";
    return std::filesystem::temp_directory_path() / "slidal" / "covers";
}

void sweep_partial_files(const std::filesystem::path &dir)
{
    std::error_code error;
    std::filesystem::directory_iterator iterator{dir, error};
    const std::filesystem::directory_iterator end;
    for (; !error && iterator != end; iterator.increment(error)) {
        if (iterator->path().extension() == ".part")
            std::filesystem::remove(iterator->path(), error);
    }
}

std::string download(cpr::Session &session, std::string_view url, const std::filesystem::path &path)
{
    session.SetUrl(cpr::Url{std::string{url}});
    const cpr::Response response = session.Get();
    if (response.error.code != cpr::ErrorCode::OK || response.status_code != 200 ||
        response.text.empty())
        return {};

    const std::string &body = response.text;

    std::filesystem::path partial = path;
    partial += ".part";

    {
        std::ofstream out{partial, std::ios::binary};
        if (!out)
            return {};
        out.write(body.data(), static_cast<std::streamsize>(body.size()));
        if (!out)
            return {};
    }

    std::error_code error;
    std::filesystem::rename(partial, path, error);
    if (error) {
        std::filesystem::remove(partial, error);
        return {};
    }
    return path.string();
}

} // namespace

ImageStore::ImageStore(Dispatcher dispatch, unsigned workers)
    : cache_dir_(default_cache_dir()), dispatch_(std::move(dispatch))
{
    std::error_code error;
    std::filesystem::create_directories(cache_dir_, error);
    sweep_partial_files(cache_dir_);

    workers_.reserve(workers);
    for (unsigned index = 0; index < workers; ++index)
        workers_.emplace_back([this] { run(); });
}

ImageStore::~ImageStore()
{
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
    }
    cv_.notify_all();
    for (auto &worker : workers_)
        if (worker.joinable())
            worker.join();
}

void ImageStore::request(std::string url, std::function<void(std::string)> on_ready)
{
    if (url.empty()) {
        dispatch_([handler = std::move(on_ready)] { handler({}); });
        return;
    }

    {
        std::lock_guard lock(mutex_);
        auto &waiters = waiters_[url];
        waiters.push_back(std::move(on_ready));
        if (waiters.size() > 1)
            return;
        queue_.push_back(url);
    }
    cv_.notify_one();
}

void ImageStore::run()
{
    cpr::Session session;
    session.SetHeader(cpr::Header{{"User-Agent", "slidal"}});
    session.SetAcceptEncoding(cpr::AcceptEncoding{{cpr::AcceptEncodingMethods::gzip}});
    session.SetTimeout(cpr::Timeout{30000});

    for (;;) {
        std::string url;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stopped_ || !queue_.empty(); });
            if (queue_.empty())
                return;
            url = std::move(queue_.front());
            queue_.pop_front();
        }

        const std::filesystem::path path = path_for(url);

        std::error_code error;
        std::string result;
        if (std::filesystem::exists(path, error))
            result = path.string();
        else
            result = download(session, url, path);

        std::vector<std::function<void(std::string)>> waiters;
        {
            std::lock_guard lock(mutex_);
            if (const auto found = waiters_.find(url); found != waiters_.end()) {
                waiters = std::move(found->second);
                waiters_.erase(found);
            }
        }

        for (auto &waiter : waiters) {
            auto handler = std::move(waiter);
            dispatch_([handler = std::move(handler), result] { handler(result); });
        }
    }
}

std::filesystem::path ImageStore::path_for(std::string_view url) const
{
    return cache_dir_ / (hex64(fnv1a64(url)) + url_extension(url));
}

} // namespace slidal
