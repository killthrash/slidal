#pragma once

#include <gio/gio.h>

#include <memory>
#include <optional>

namespace slidal::portal
{

struct Reply {
    guint32 response;
    std::unique_ptr<GVariant, decltype(&g_variant_unref)> results;
};

// The arguments tuple contains the method's arguments before the options dictionary.
// Waits for the portal response on a private GLib context, blocking the caller.
std::optional<Reply> request(const char *interface, const char *method,
                             GVariantBuilder &arguments, GVariantBuilder &options,
                             unsigned timeout_seconds);

} // namespace slidal::portal
