#include "core/power/power_monitor.h"

#include <windows.h>
#include <powerbase.h>
#include <powrprof.h>

#include <utility>

namespace slidal::power
{
namespace
{

class PowerMonitorWin : public PowerMonitor
{
  public:
    explicit PowerMonitorWin(std::function<void(bool)> on_sleep_changed) : on_sleep_changed_(std::move(on_sleep_changed))
    {
        DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS params{};
        params.Callback = &PowerMonitorWin::device_notify_callback;
        params.Context = this;
        if (PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &params,
                                                   &registration_) != ERROR_SUCCESS)
            registration_ = nullptr;
    }

    ~PowerMonitorWin() override
    {
        if (registration_)
            PowerUnregisterSuspendResumeNotification(registration_);
    }

  private:
    static ULONG CALLBACK device_notify_callback(PVOID context, ULONG type, PVOID setting)
    {
        (void)setting;
        static_cast<PowerMonitorWin *>(context)->on_notify(type);
        return ERROR_SUCCESS;
    }

    void on_notify(ULONG type)
    {
        if ((type == PBT_APMSUSPEND || type == PBT_APMRESUMEAUTOMATIC) && on_sleep_changed_)
            on_sleep_changed_(type == PBT_APMSUSPEND);
    }

    std::function<void(bool)> on_sleep_changed_;
    HPOWERNOTIFY registration_{nullptr};
};

} // namespace

std::unique_ptr<PowerMonitor> PowerMonitor::create(std::function<void(bool)> on_sleep_changed)
{
    return std::make_unique<PowerMonitorWin>(std::move(on_sleep_changed));
}

} // namespace slidal::power
