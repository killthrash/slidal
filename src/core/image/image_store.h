#pragma once

#include "core/dispatch.h"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace slidal
{

inline constexpr unsigned k_image_workers = 4;

[[nodiscard]] std::string url_extension(std::string_view url);

struct CoverCacheSummary {
    std::uintmax_t bytes{0};
    std::size_t files{0};
};

[[nodiscard]] CoverCacheSummary clear_cover_cache();

class ImageStore
{
  public:
    explicit ImageStore(Dispatcher dispatch, unsigned workers = k_image_workers);
    ~ImageStore();

    ImageStore(const ImageStore &) = delete;
    ImageStore &operator=(const ImageStore &) = delete;

    void request(std::string url, std::function<void(std::string)> on_ready);

  private:
    void run();
    [[nodiscard]] std::filesystem::path path_for(std::string_view url) const;

    std::filesystem::path cache_dir_;
    Dispatcher dispatch_;
    std::vector<std::thread> workers_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::string> queue_;
    std::unordered_map<std::string, std::vector<std::function<void(std::string)>>> waiters_;
    bool stopped_{false};
};

} // namespace slidal
