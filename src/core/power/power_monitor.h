#pragma once

#include <functional>
#include <memory>

namespace slidal::power
{

class PowerMonitor
{
  public:
    static std::unique_ptr<PowerMonitor> create(std::function<void(bool)> on_sleep_changed);

    virtual ~PowerMonitor() = default;

  protected:
    PowerMonitor() = default;
};

} // namespace slidal::power
