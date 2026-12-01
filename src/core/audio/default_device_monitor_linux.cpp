#include "core/audio/default_device_monitor.h"

#ifdef SLIDAL_HAVE_PULSE
#include <pulse/pulseaudio.h>

#include <optional>
#include <string>
#include <utility>
#endif

namespace slidal::audio
{
#ifdef SLIDAL_HAVE_PULSE
namespace
{

class DefaultDeviceMonitorLinux final : public DefaultDeviceMonitor
{
  public:
    explicit DefaultDeviceMonitorLinux(std::function<void(bool)> on_outputs_changed)
        : on_outputs_changed_(std::move(on_outputs_changed))
    {
    }

    bool start()
    {
        loop_ = pa_threaded_mainloop_new();
        if (!loop_)
            return false;
        context_ = pa_context_new(pa_threaded_mainloop_get_api(loop_), "Slidal");
        if (!context_)
            return false;

        pa_context_set_state_callback(context_, state_changed, this);
        pa_context_set_subscribe_callback(context_, server_changed, this);
        if (pa_context_connect(context_, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0)
            return false;
        running_ = pa_threaded_mainloop_start(loop_) == 0;
        return running_;
    }

    ~DefaultDeviceMonitorLinux() override
    {
        if (running_)
            pa_threaded_mainloop_stop(loop_);
        if (context_) {
            pa_context_set_state_callback(context_, nullptr, nullptr);
            pa_context_set_subscribe_callback(context_, nullptr, nullptr);
            pa_context_disconnect(context_);
            pa_context_unref(context_);
        }
        if (loop_)
            pa_threaded_mainloop_free(loop_);
    }

  private:
    static void state_changed(pa_context *context, void *data)
    {
        if (pa_context_get_state(context) != PA_CONTEXT_READY)
            return;
        constexpr auto mask = static_cast<pa_subscription_mask_t>(PA_SUBSCRIPTION_MASK_SERVER | PA_SUBSCRIPTION_MASK_SINK);
        if (auto *operation = pa_context_subscribe(context, mask, nullptr, nullptr))
            pa_operation_unref(operation);
        read_default_sink(context, data);
    }

    static void server_changed(pa_context *context, pa_subscription_event_type_t event,
                               uint32_t, void *data)
    {
        if ((event & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) == PA_SUBSCRIPTION_EVENT_SERVER)
            read_default_sink(context, data);
        else if ((event & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) == PA_SUBSCRIPTION_EVENT_SINK &&
                 (event & PA_SUBSCRIPTION_EVENT_TYPE_MASK) != PA_SUBSCRIPTION_EVENT_CHANGE)
            static_cast<DefaultDeviceMonitorLinux *>(data)->on_outputs_changed_(false);
    }

    static void read_default_sink(pa_context *context, void *data)
    {
        if (auto *operation = pa_context_get_server_info(context, server_info, data))
            pa_operation_unref(operation);
    }

    static void server_info(pa_context *, const pa_server_info *info, void *data)
    {
        if (!info)
            return;
        auto &monitor = *static_cast<DefaultDeviceMonitorLinux *>(data);
        std::string sink = info->default_sink_name ? info->default_sink_name : "";
        const bool changed = monitor.default_sink_ && *monitor.default_sink_ != sink;
        monitor.default_sink_ = std::move(sink);
        if (changed)
            monitor.on_outputs_changed_(true);
    }

    std::function<void(bool)> on_outputs_changed_;
    std::optional<std::string> default_sink_;
    pa_threaded_mainloop *loop_{nullptr};
    pa_context *context_{nullptr};
    bool running_{false};
};

} // namespace
#endif

std::unique_ptr<DefaultDeviceMonitor> DefaultDeviceMonitor::create(
    [[maybe_unused]] std::function<void(bool)> on_outputs_changed)
{
#ifdef SLIDAL_HAVE_PULSE
    // shortcut: monitor the initial PulseAudio connection, add reconnection if server restarts need recovery.
    auto monitor = std::make_unique<DefaultDeviceMonitorLinux>(std::move(on_outputs_changed));
    if (monitor->start())
        return monitor;
#endif
    return nullptr;
}

} // namespace slidal::audio
