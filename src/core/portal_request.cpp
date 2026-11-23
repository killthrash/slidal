#include "core/portal_request.h"

#include <algorithm>
#include <string>

namespace slidal::portal
{
namespace
{

constexpr auto portal_name = "org.freedesktop.portal.Desktop";
constexpr auto portal_path = "/org/freedesktop/portal/desktop";
constexpr auto request_interface = "org.freedesktop.portal.Request";

struct PendingRequest {
    GMainLoop *loop;
    std::optional<Reply> reply;
};

void receive_response(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                      const gchar *, GVariant *parameters, gpointer data)
{
    auto &pending = *static_cast<PendingRequest *>(data);
    if (g_variant_is_of_type(parameters, G_VARIANT_TYPE("(ua{sv})"))) {
        guint32 response = 0;
        GVariant *results = nullptr;
        g_variant_get(parameters, "(u@a{sv})", &response, &results);
        pending.reply = Reply{response, {results, g_variant_unref}};
    }
    g_main_loop_quit(pending.loop);
}

} // namespace

std::optional<Reply> request(const char *interface, const char *method,
                             GVariantBuilder &arguments, GVariantBuilder &options,
                             unsigned timeout_seconds)
{
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus)
        return std::nullopt;

    g_autofree gchar *uuid = g_uuid_string_random();
    std::string token = "slidal_" + std::string(uuid);
    std::replace(token.begin(), token.end(), '-', '_');
    std::string sender = g_dbus_connection_get_unique_name(bus) + 1;
    std::replace(sender.begin(), sender.end(), '.', '_');
    const std::string request_path = std::string(portal_path) + "/request/" + sender + "/" + token;

    g_autoptr(GMainContext) context = g_main_context_new();
    g_autoptr(GMainLoop) loop = g_main_loop_new(context, false);
    g_autoptr(GSource) timeout = g_timeout_source_new_seconds(timeout_seconds);
    PendingRequest pending{loop, std::nullopt};
    g_source_set_callback(timeout, [](gpointer data) -> gboolean {
        g_main_loop_quit(static_cast<GMainLoop *>(data));
        return G_SOURCE_REMOVE;
    }, loop, nullptr);
    g_source_attach(timeout, context);

    g_main_context_push_thread_default(context);
    // Subscribe before calling the method so an immediate response is received.
    const guint subscription = g_dbus_connection_signal_subscribe(
        bus, portal_name, request_interface, "Response", request_path.c_str(), nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE, receive_response, &pending, nullptr);

    g_variant_builder_add(&options, "{sv}", "handle_token", g_variant_new_string(token.c_str()));
    g_variant_builder_add_value(&arguments, g_variant_builder_end(&options));
    g_autoptr(GVariant) result = g_dbus_connection_call_sync(
        bus, portal_name, portal_path, interface, method, g_variant_builder_end(&arguments),
        G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr);
    const gchar *returned_path = nullptr;
    if (result) {
        g_variant_get(result, "(&o)", &returned_path);
        if (request_path == returned_path)
            g_main_loop_run(loop);
    }

    g_dbus_connection_signal_unsubscribe(bus, subscription);
    g_source_destroy(timeout);
    g_main_context_pop_thread_default(context);
    if (returned_path && !pending.reply) {
        g_dbus_connection_call(bus, portal_name, returned_path, request_interface, "Close",
                               nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr,
                               nullptr);
    }
    return std::move(pending.reply);
}

} // namespace slidal::portal
