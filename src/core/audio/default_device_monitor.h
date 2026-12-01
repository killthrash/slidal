#pragma once

#include <functional>
#include <memory>

namespace slidal::audio
{

class DefaultDeviceMonitor
{
  public:
    static std::unique_ptr<DefaultDeviceMonitor> create(
        std::function<void(bool default_changed)> on_outputs_changed);

    virtual ~DefaultDeviceMonitor() = default;

  protected:
    DefaultDeviceMonitor() = default;
};

} // namespace slidal::audio
