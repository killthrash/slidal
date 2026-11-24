#include "core/single_instance.h"

#include <gio/gio.h>

#include <thread>
#include <utility>

namespace slidal::single_instance
{
namespace
{

constexpr auto k_bus_name = "io.github.szaaamerik.slidal";
constexpr auto k_object_path = "/io/github/szaaamerik/slidal";
constexpr int k_call_timeout_ms = 1000;
constexpr guint32 k_do_not_queue = 4;
constexpr guint32 k_primary_owner = 1;
constexpr guint32 k_name_exists = 3;

constexpr auto k_introspection = R"xml(
<node>
  <interface name="io.github.szaaamerik.slidal">
    <method name="ForwardArgs">
      <arg type="ay" direction="in"/>
    </method>
  </interface>
</node>
)xml";

void receive_args(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *,
                  GVariant *parameters, GDBusMethodInvocation *invocation, gpointer data)
{
    GVariant *bytes = g_variant_get_child_value(parameters, 0);
    gsize size = 0;
    const auto *frame = static_cast<const char *>(g_variant_get_fixed_array(bytes, &size, 1));
    auto args = size >= 4 ? detail::decode_args(std::string_view(frame, size)) : std::nullopt;
    g_variant_unref(bytes);

    if (!args) {
        g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                                                     "Invalid argument frame");
        return;
    }

    auto &handler = *static_cast<Guard::RemoteArgsHandler *>(data);
    handler(std::move(*args));
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

constexpr GDBusInterfaceVTable k_vtable{receive_args, nullptr, nullptr, {}};

guint32 claim_name(GDBusConnection *connection)
{
    GVariant *reply = g_dbus_connection_call_sync(
        connection, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "RequestName", g_variant_new("(su)", k_bus_name, k_do_not_queue), G_VARIANT_TYPE("(u)"),
        G_DBUS_CALL_FLAGS_NONE, k_call_timeout_ms, nullptr, nullptr);
    if (!reply)
        return 0;

    guint32 result = 0;
    g_variant_get(reply, "(u)", &result);
    g_variant_unref(reply);
    return result;
}

GVariant *forward_args(GDBusConnection *connection, const std::vector<std::string> &args, GError **error)
{
    const auto frame = detail::encode_args(args);
    if (frame.size() > k_max_message_bytes || args.size() > 4096)
        return nullptr;

    return g_dbus_connection_call_sync(
        connection, k_bus_name, k_object_path, k_bus_name, "ForwardArgs",
        g_variant_new("(@ay)", g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, frame.data(), frame.size(), 1)),
        G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NO_AUTO_START, k_call_timeout_ms, nullptr, error);
}

} // namespace

struct Guard::Impl {
    explicit Impl(RemoteArgsHandler on_remote_args) : handler(std::move(on_remote_args))
    {
        GMainContext *context = g_main_context_new();
        loop = g_main_loop_new(context, FALSE);
        g_main_context_unref(context);
    }

    ~Impl()
    {
        if (listener.joinable()) {
            // Queue the stop even if the listener has yet to enter g_main_loop_run().
            GSource *stop = g_idle_source_new();
            g_source_set_priority(stop, G_PRIORITY_HIGH);
            g_source_set_callback(stop, [](gpointer data) -> gboolean {
                g_main_loop_quit(static_cast<GMainLoop *>(data));
                return G_SOURCE_REMOVE;
            }, loop, nullptr);
            g_source_attach(stop, g_main_loop_get_context(loop));
            g_source_unref(stop);
            listener.join();
        }
        if (registration)
            g_dbus_connection_unregister_object(connection, registration);
        if (connection) {
            g_dbus_connection_close_sync(connection, nullptr, nullptr);
            g_object_unref(connection);
        }
        g_main_loop_unref(loop);
    }

    RemoteArgsHandler handler;
    GMainLoop *loop;
    GDBusConnection *connection{nullptr};
    guint registration{0};
    std::thread listener;
};

Guard::Guard(std::vector<std::string> args, RemoteArgsHandler on_remote_args)
{
    primary_ = true;
    auto *address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!address)
        return;

    auto impl = std::make_unique<Impl>(std::move(on_remote_args));
    GMainContext *context = g_main_loop_get_context(impl->loop);
    impl->connection = g_dbus_connection_new_for_address_sync(
        address, static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                  G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, nullptr, nullptr);
    g_free(address);
    if (!impl->connection)
        return;

    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(k_introspection, nullptr);
    if (!node)
        return;
    // Export before claiming the name so concurrent launches can call us immediately.
    g_main_context_push_thread_default(context);
    impl->registration = g_dbus_connection_register_object(
        impl->connection, k_object_path, node->interfaces[0], &k_vtable, &impl->handler, nullptr, nullptr);
    g_main_context_pop_thread_default(context);
    g_dbus_node_info_unref(node);
    if (!impl->registration)
        return;

    auto ownership = claim_name(impl->connection);
    if (ownership == k_name_exists) {
        GError *error = nullptr;
        if (GVariant *reply = forward_args(impl->connection, args, &error)) {
            g_variant_unref(reply);
            primary_ = false;
            return;
        }
        // If the primary exited during handoff, try taking its place.
        if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_NAME_HAS_NO_OWNER) ||
            g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN))
            ownership = claim_name(impl->connection);
        g_clear_error(&error);
    }
    if (ownership != k_primary_owner)
        return;

    impl->listener = std::thread([loop = impl->loop] { g_main_loop_run(loop); });
    impl_ = std::move(impl);
}

Guard::~Guard() = default;

void raise_native_window(void *) {}

} // namespace slidal::single_instance
