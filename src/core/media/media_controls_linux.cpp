#include "core/media/media_controls.h"

#include <gio/gio.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>

namespace slidal::media
{
namespace
{

constexpr auto bus_name = "org.mpris.MediaPlayer2.io.github.szaaamerik.slidal";
constexpr auto object_path = "/org/mpris/MediaPlayer2";
constexpr auto player_interface = "org.mpris.MediaPlayer2.Player";
constexpr auto no_track = "/org/mpris/MediaPlayer2/TrackList/NoTrack";
constexpr auto introspection = R"xml(
<node>
  <interface name="org.mpris.MediaPlayer2">
    <method name="Raise"/>
    <method name="Quit"/>
    <property name="CanQuit" type="b" access="read"/>
    <property name="CanRaise" type="b" access="read"/>
    <property name="HasTrackList" type="b" access="read"/>
    <property name="Identity" type="s" access="read"/>
    <property name="DesktopEntry" type="s" access="read"/>
    <property name="SupportedUriSchemes" type="as" access="read"/>
    <property name="SupportedMimeTypes" type="as" access="read"/>
  </interface>
  <interface name="org.mpris.MediaPlayer2.Player">
    <method name="Play"/>
    <method name="Pause"/>
    <method name="PlayPause"/>
    <method name="Stop"/>
    <method name="Next"/>
    <method name="Previous"/>
    <method name="Seek"><arg type="x" direction="in"/></method>
    <method name="SetPosition"><arg type="o" direction="in"/><arg type="x" direction="in"/></method>
    <method name="OpenUri"><arg type="s" direction="in"/></method>
    <signal name="Seeked"><arg type="x"/></signal>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="Rate" type="d" access="readwrite"/>
    <property name="MinimumRate" type="d" access="read"/>
    <property name="MaximumRate" type="d" access="read"/>
    <property name="Metadata" type="a{sv}" access="read"/>
    <property name="Volume" type="d" access="readwrite"/>
    <property name="Position" type="x" access="read"/>
    <property name="CanGoNext" type="b" access="read"/>
    <property name="CanGoPrevious" type="b" access="read"/>
    <property name="CanPlay" type="b" access="read"/>
    <property name="CanPause" type="b" access="read"/>
    <property name="CanSeek" type="b" access="read"/>
    <property name="CanControl" type="b" access="read"/>
  </interface>
</node>
)xml";

gint64 microseconds(std::uint64_t milliseconds)
{
    constexpr auto limit = std::numeric_limits<gint64>::max() / 1000;
    return static_cast<gint64>(std::min<std::uint64_t>(milliseconds, limit)) * 1000;
}

class Mpris final : public MediaControls
{
  public:
    explicit Mpris(const MediaControlsSink &sink) : sink_(sink)
    {
        g_autoptr(GMainContext) context = g_main_context_new();
        loop_ = g_main_loop_new(context, false);
    }

    ~Mpris() override
    {
        if (listener_.joinable()) {
            // Schedule the quit even if the listener has yet to enter its loop.
            g_autoptr(GSource) stop = g_idle_source_new();
            g_source_set_priority(stop, G_PRIORITY_HIGH);
            g_source_set_callback(stop, [](gpointer loop) -> gboolean {
                g_main_loop_quit(static_cast<GMainLoop *>(loop));
                return G_SOURCE_REMOVE;
            }, loop_, nullptr);
            g_source_attach(stop, g_main_loop_get_context(loop_));
            listener_.join();
        }
        if (connection_) {
            for (const auto id : registrations_) {
                if (id)
                    g_dbus_connection_unregister_object(connection_, id);
            }
            g_dbus_connection_close_sync(connection_, nullptr, nullptr);
            g_object_unref(connection_);
        }
        g_main_loop_unref(loop_);
    }

    bool start()
    {
        g_autofree gchar *address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
        if (!address)
            return false;
        connection_ = g_dbus_connection_new_for_address_sync(
            address, static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                      G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
            nullptr, nullptr, nullptr);
        if (!connection_)
            return false;

        g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(introspection, nullptr);
        if (!node)
            return false;

        static const GDBusInterfaceVTable vtable{method_call, get_property, set_property, {}};
        auto *context = g_main_loop_get_context(loop_);
        g_main_context_push_thread_default(context);
        for (unsigned i = 0; i < 2; ++i)
            registrations_[i] = g_dbus_connection_register_object(
                connection_, object_path, node->interfaces[i], &vtable, this, nullptr, nullptr);
        g_main_context_pop_thread_default(context);
        if (!registrations_[0] || !registrations_[1])
            return false;

        constexpr guint32 do_not_queue = 4;
        constexpr guint32 primary_owner = 1;
        g_autoptr(GVariant) result = g_dbus_connection_call_sync(
            connection_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
            "RequestName", g_variant_new("(su)", bus_name, do_not_queue), G_VARIANT_TYPE("(u)"),
            G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
        guint32 ownership = 0;
        if (result)
            g_variant_get(result, "(u)", &ownership);
        if (ownership != primary_owner)
            return false;

        listener_ = std::thread([loop = loop_] { g_main_loop_run(loop); });
        return true;
    }

    void set_metadata(const MediaMetadata &metadata) override
    {
        std::lock_guard lock(mutex_);
        const bool track_changed = track_token_ != metadata.track_token;
        if (!track_changed && title_ == metadata.title && artist_ == metadata.artist &&
            album_ == metadata.album && art_url_ == metadata.art_url)
            return;
        if (track_changed) {
            track_token_ = metadata.track_token;
            track_path_ = track_token_
                ? "/io/github/szaaamerik/slidal/track/" + std::to_string(track_token_)
                : no_track;
            position_ = 0;
            duration_ = microseconds(metadata.duration_ms);
        }
        title_ = metadata.title;
        artist_ = metadata.artist;
        album_ = metadata.album;
        art_url_ = metadata.art_url;
        changed({"Metadata", "CanPlay", "CanPause", "CanSeek"});
    }

    void set_status(PlaybackStatus status) override
    {
        std::lock_guard lock(mutex_);
        if (status_ != status) {
            status_ = status;
            changed({"PlaybackStatus", "CanSeek"});
        }
    }

    void set_position(std::uint64_t position_ms, std::uint64_t duration_ms) override
    {
        std::lock_guard lock(mutex_);
        if (!track_token_)
            return;
        if (duration_ms && duration_ != microseconds(duration_ms)) {
            duration_ = microseconds(duration_ms);
            changed({"Metadata", "CanSeek"});
        }
        position_ = std::min(microseconds(position_ms), duration_);
    }

    void notify_seek(std::uint64_t position_ms) override
    {
        std::lock_guard lock(mutex_);
        if (!track_token_)
            return;
        position_ = std::min(microseconds(position_ms), duration_);
        g_dbus_connection_emit_signal(connection_, nullptr, object_path, player_interface,
                                      "Seeked", g_variant_new("(x)", position_), nullptr);
    }

    void set_navigation(bool next, bool previous) override
    {
        std::lock_guard lock(mutex_);
        if (can_next_ != next || can_previous_ != previous) {
            can_next_ = next;
            can_previous_ = previous;
            changed({"CanGoNext", "CanGoPrevious"});
        }
    }

    void set_volume(double volume) override
    {
        std::lock_guard lock(mutex_);
        if (volume_ != volume) {
            volume_ = volume;
            changed({"Volume"});
        }
    }

  private:
    GVariant *property(std::string_view name) const
    {
        if (name == "Identity") return g_variant_new_string("Slidal");
        if (name == "DesktopEntry") return g_variant_new_string("io.github.szaaamerik.slidal");
        if (name == "SupportedUriSchemes" || name == "SupportedMimeTypes")
            return g_variant_new_strv(nullptr, 0);
        if (name == "CanQuit" || name == "CanRaise" || name == "HasTrackList")
            return g_variant_new_boolean(false);
        if (name == "PlaybackStatus") {
            const char *status = status_ == PlaybackStatus::playing ? "Playing" :
                                 status_ == PlaybackStatus::paused ? "Paused" : "Stopped";
            return g_variant_new_string(status);
        }
        if (name == "Rate" || name == "MinimumRate" || name == "MaximumRate")
            return g_variant_new_double(1.0);
        if (name == "Volume") return g_variant_new_double(volume_);
        if (name == "Position") return g_variant_new_int64(position_);
        if (name == "CanControl") return g_variant_new_boolean(true);
        if (name == "CanPlay" || name == "CanPause") return g_variant_new_boolean(track_token_ != 0);
        if (name == "CanSeek") return g_variant_new_boolean(can_seek());
        if (name == "CanGoNext") return g_variant_new_boolean(can_next_);
        if (name == "CanGoPrevious") return g_variant_new_boolean(can_previous_);

        GVariantBuilder metadata = G_VARIANT_BUILDER_INIT(G_VARIANT_TYPE_VARDICT);
        if (track_token_) {
            g_variant_builder_add(&metadata, "{sv}", "mpris:trackid", g_variant_new_object_path(track_path_.c_str()));
            g_variant_builder_add(&metadata, "{sv}", "mpris:length", g_variant_new_int64(duration_));
            g_variant_builder_add(&metadata, "{sv}", "xesam:title", g_variant_new_string(title_.c_str()));
            g_variant_builder_add(&metadata, "{sv}", "xesam:album", g_variant_new_string(album_.c_str()));
            const char *artists[] = {artist_.c_str()};
            g_variant_builder_add(&metadata, "{sv}", "xesam:artist", g_variant_new_strv(artists, 1));
            if (!art_url_.empty())
                g_variant_builder_add(&metadata, "{sv}", "mpris:artUrl", g_variant_new_string(art_url_.c_str()));
        }
        return g_variant_builder_end(&metadata);
    }

    void changed(std::initializer_list<const char *> properties) const
    {
        GVariantBuilder updates = G_VARIANT_BUILDER_INIT(G_VARIANT_TYPE_VARDICT);
        for (const auto *name : properties)
            g_variant_builder_add(&updates, "{sv}", name, property(name));
        g_dbus_connection_emit_signal(
            connection_, nullptr, object_path, "org.freedesktop.DBus.Properties", "PropertiesChanged",
            g_variant_new("(s@a{sv}@as)", player_interface, g_variant_builder_end(&updates),
                          g_variant_new_strv(nullptr, 0)), nullptr);
    }

    bool can_seek() const
    {
        return track_token_ && duration_ > 0 && status_ != PlaybackStatus::stopped;
    }

    static GVariant *get_property(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                                  const gchar *name, GError **, gpointer user)
    {
        auto &self = *static_cast<Mpris *>(user);
        std::lock_guard lock(self.mutex_);
        return self.property(name);
    }

    static gboolean set_property(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                                 const gchar *name, GVariant *value, GError **error, gpointer user)
    {
        auto &self = *static_cast<Mpris *>(user);
        const double number = g_variant_get_double(value);
        if (std::string_view{name} == "Volume" && std::isfinite(number)) {
            self.sink_.volume(std::clamp(number, 0.0, 1.0));
            return true;
        }
        if (std::string_view{name} == "Rate" && number == 1.0)
            return true;
        g_set_error_literal(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "Unsupported value");
        return false;
    }

    static void method_call(GDBusConnection *, const gchar *, const gchar *, const gchar *,
                            const gchar *method, GVariant *args, GDBusMethodInvocation *invocation,
                            gpointer user)
    {
        auto &self = *static_cast<Mpris *>(user);
        self.handle_method(method, args);
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }

    void handle_method(std::string_view method, GVariant *args)
    {
        std::lock_guard lock(mutex_);
        if (!track_token_)
            return;
        if (method == "Play") return sink_.play();
        if (method == "Pause") return sink_.pause();
        if (method == "PlayPause") return sink_.toggle();
        if (method == "Stop") return sink_.stop();
        if (method == "Next" && can_next_) return sink_.next();
        if (method == "Previous" && can_previous_) return sink_.previous();

        if (!can_seek())
            return;

        if (method == "SetPosition") {
            const gchar *id = nullptr;
            gint64 target = 0;
            g_variant_get(args, "(&ox)", &id, &target);
            if (track_path_ == id && target >= 0 && target <= duration_)
                sink_.seek_ms(target / 1000, track_token_);
        } else if (method == "Seek") {
            gint64 offset = 0;
            g_variant_get(args, "(x)", &offset);
            if (offset <= duration_ - position_)
                sink_.seek_ms(std::max<gint64>(0, position_ + offset) / 1000, track_token_);
            else if (can_next_)
                sink_.next();
            else
                sink_.stop();
        }
    }

    MediaControlsSink sink_;
    GMainLoop *loop_;
    GDBusConnection *connection_{nullptr};
    guint registrations_[2]{};
    std::thread listener_;
    std::mutex mutex_;
    PlaybackStatus status_{PlaybackStatus::stopped};
    std::uint64_t track_token_{0};
    std::string track_path_{no_track};
    std::string title_, artist_, album_, art_url_;
    gint64 duration_{0};
    gint64 position_{0};
    double volume_{1.0};
    bool can_next_{false};
    bool can_previous_{false};
};

} // namespace

std::unique_ptr<MediaControls> MediaControls::create(void *, const MediaControlsSink &sink)
{
    auto controls = std::make_unique<Mpris>(sink);
    if (!controls->start())
        return {};
    return controls;
}

} // namespace slidal::media
