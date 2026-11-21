#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace slidal
{

class TextCollator
{
  public:
    explicit TextCollator(std::string locale);
    ~TextCollator();

    TextCollator(const TextCollator &) = delete;
    TextCollator &operator=(const TextCollator &) = delete;

    [[nodiscard]] int compare(std::string_view lhs, std::string_view rhs) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slidal
