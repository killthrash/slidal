#include "core/power/power_monitor.h"

#include <gio/gio.h>

#include <thread>
#include <utility>

namespace slidal::power
{
namespace
{

class PowerMonitorLinux final : public PowerMonitor
{
  public:
    explicit PowerMonitorLinux(std::function<void(bool)> on_sleep_changed)
        : on_sleep_changed_(std::move(on_sleep_changed)), listener_([this](std::stop_token stop) { listen(stop); })
    {
    }

  private:
    static void prepare_for_sleep(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                                  const gchar *, GVariant *parameters, gpointer data)
    {
        if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(b)")))
            return;

        gboolean sleeping = FALSE;
        g_variant_get(parameters, "(b)", &sleeping);
        auto &monitor = *static_cast<PowerMonitorLinux *>(data);
        if (monitor.on_sleep_changed_)
            monitor.on_sleep_changed_(sleeping != FALSE);
    }

    void listen(std::stop_token stop)
    {
        GMainContext *context = g_main_context_new();
        g_main_context_push_thread_default(context);
        GCancellable *cancel = g_cancellable_new();
        {
            std::stop_callback cancel_on_stop(stop, [cancel] { g_cancellable_cancel(cancel); });
            GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, cancel, nullptr);
            if (bus) {
                const guint subscription = g_dbus_connection_signal_subscribe(
                    bus, "org.freedesktop.login1", "org.freedesktop.login1.Manager",
                    "PrepareForSleep", "/org/freedesktop/login1", nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
                    prepare_for_sleep, this, nullptr);
                GSource *wake_on_stop = g_cancellable_source_new(cancel);
                g_source_set_callback(wake_on_stop, G_SOURCE_FUNC(+[](GCancellable *, gpointer) {
                    return G_SOURCE_REMOVE;
                }), nullptr, nullptr);
                g_source_attach(wake_on_stop, context);
                while (!stop.stop_requested())
                    g_main_context_iteration(context, TRUE);
                g_source_destroy(wake_on_stop);
                g_source_unref(wake_on_stop);
                g_dbus_connection_signal_unsubscribe(bus, subscription);
                g_object_unref(bus);
            }
        }
        g_object_unref(cancel);
        g_main_context_pop_thread_default(context);
        g_main_context_unref(context);
    }

    std::function<void(bool)> on_sleep_changed_;
    std::jthread listener_;
};

} // namespace

std::unique_ptr<PowerMonitor> PowerMonitor::create(std::function<void(bool)> on_sleep_changed)
{
    return std::make_unique<PowerMonitorLinux>(std::move(on_sleep_changed));
}

} // namespace slidal::power
