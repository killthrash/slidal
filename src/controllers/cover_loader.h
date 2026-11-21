#pragma once

#include "core/dispatch.h"
#include "core/image/image_store.h"

#include <slint.h>

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace slidal
{

class CoverLoader
{
  public:
    explicit CoverLoader(Dispatcher dispatch, unsigned workers = k_image_workers);

    [[nodiscard]] slint::Image get(std::string_view url) const;
    void when_ready(std::string url, std::function<void(slint::Image)> callback);
    void when_path_ready(std::string url, std::function<void(std::string)> callback);

  private:
    void on_ready(std::string url, std::string path);

    ImageStore store_;
    std::unordered_map<std::string, slint::Image> images_;
    std::unordered_map<std::string, std::vector<std::function<void(slint::Image)>>> pending_;
};

} // namespace slidal
