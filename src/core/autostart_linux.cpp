#include "core/autostart.h"

#include "core/app_paths.h"
#include "core/portal_request.h"

#include <gio/gio.h>
#include <unistd.h>

#include <filesystem>
#include <string>
#include <string_view>

namespace slidal::autostart
{
namespace
{

constexpr auto desktop_group = G_KEY_FILE_DESKTOP_GROUP;

bool flatpak()
{
    return g_file_test("/.flatpak-info", G_FILE_TEST_IS_REGULAR);
}

std::filesystem::path registration()
{
    const auto settings = settings_file();
    if (settings.empty())
        return {};
    const auto app_config = settings.parent_path();
    if (flatpak())
        return app_config / "portal-autostart";
    return app_config.parent_path() / "autostart" / "slidal-native.desktop";
}

std::string executable()
{
    if (const auto *image = g_getenv("APPIMAGE"); image && g_path_is_absolute(image))
        return image;

    std::error_code error;
    return std::filesystem::read_symlink("/proc/self/exe", error).string();
}

std::string desktop_exec(std::string_view path)
{
    std::string command = "\"";
    for (const char ch : path) {
        if (std::string_view{"\"`$\\"}.find(ch) != std::string_view::npos)
            command += '\\';
        if (ch == '%')
            command += '%';
        command += ch;
    }
    return command + '"';
}

bool valid_target(std::string_view target)
{
    return !target.empty() && target.find_first_of("=\r\n") == std::string_view::npos;
}

void write_registration(const std::filesystem::path &path, GKeyFile *entry,
                        const std::string &target)
{
    g_key_file_set_string(entry, desktop_group, "Exec", desktop_exec(target).c_str());
    g_key_file_set_string(entry, desktop_group, "TryExec", target.c_str());
    gsize length = 0;
    g_autofree gchar *contents = g_key_file_to_data(entry, &length, nullptr);
    g_file_set_contents_full(path.c_str(), contents, length, G_FILE_SET_CONTENTS_CONSISTENT,
                             0600, nullptr);
}

void set_portal_autostart(bool enable, const std::filesystem::path &path)
{
    g_auto(GVariantBuilder) arguments = G_VARIANT_BUILDER_INIT(G_VARIANT_TYPE_TUPLE);
    g_variant_builder_add(&arguments, "s", "");
    g_auto(GVariantBuilder) options = G_VARIANT_BUILDER_INIT(G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "reason",
                          g_variant_new_string("Allow Slidal to open when you sign in"));
    g_variant_builder_add(&options, "{sv}", "autostart", g_variant_new_boolean(enable));
    auto reply = portal::request("org.freedesktop.portal.Background", "RequestBackground",
                                 arguments, options, 90);

    // The sandbox cannot read the host registration. Save the last confirmed state.
    gboolean autostart = false;
    if (reply && reply->response <= 1 &&
        g_variant_lookup(reply->results.get(), "autostart", "b", &autostart))
        g_file_set_contents_full(path.c_str(), autostart ? "1" : "0", 1,
                                 G_FILE_SET_CONTENTS_CONSISTENT, 0600, nullptr);
}

} // namespace

void repair_appimage_registration()
{
    const auto *image = g_getenv("APPIMAGE");
    if (!image || !g_path_is_absolute(image) || !valid_target(image) ||
        access(image, X_OK) != 0 || flatpak())
        return;

    const auto path = registration();
    g_autoptr(GKeyFile) entry = g_key_file_new();
    if (path.empty() ||
        !g_key_file_load_from_file(entry, path.c_str(), G_KEY_FILE_KEEP_COMMENTS, nullptr) ||
        g_key_file_get_boolean(entry, desktop_group, "Hidden", nullptr))
        return;

    g_autofree gchar *previous = g_key_file_get_string(entry, desktop_group, "TryExec", nullptr);
    g_autofree gchar *command = g_key_file_get_string(entry, desktop_group, "Exec", nullptr);
    if (!previous || !g_path_is_absolute(previous) || !command ||
        desktop_exec(previous) != command)
        return;

    std::error_code error;
    const auto status = std::filesystem::status(previous, error);
    if (status.type() == std::filesystem::file_type::not_found &&
        error == std::errc::no_such_file_or_directory)
        write_registration(path, entry, image);
}

bool enabled()
{
    const auto path = registration();
    if (path.empty())
        return false;
    if (flatpak()) {
        g_autofree gchar *value = nullptr;
        return g_file_get_contents(path.c_str(), &value, nullptr, nullptr) && value[0] == '1';
    }

    g_autoptr(GKeyFile) entry = g_key_file_new();
    if (!g_key_file_load_from_file(entry, path.c_str(), G_KEY_FILE_NONE, nullptr) ||
        g_key_file_get_boolean(entry, desktop_group, "Hidden", nullptr))
        return false;
    g_autofree gchar *command = g_key_file_get_string(entry, desktop_group, "Exec", nullptr);
    const auto target = executable();
    return command && !target.empty() && access(target.c_str(), X_OK) == 0 &&
           desktop_exec(target) == command;
}

void set_enabled(bool enable)
{
    const auto path = registration();
    if (path.empty())
        return;
    if (!enable && !flatpak()) {
        unlink(path.c_str());
        return;
    }
    if (g_mkdir_with_parents(path.parent_path().c_str(), 0700) != 0)
        return;
    if (flatpak()) {
        set_portal_autostart(enable, path);
        return;
    }

    const auto target = executable();
    if (!valid_target(target) || access(target.c_str(), X_OK) != 0)
        return;

    g_autoptr(GKeyFile) entry = g_key_file_new();
    g_key_file_set_string(entry, desktop_group, "Type", "Application");
    g_key_file_set_string(entry, desktop_group, "Name", "Slidal");
    write_registration(path, entry, target);
}

} // namespace slidal::autostart
