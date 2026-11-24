#include "core/webview_runtime.h"

#include <webkit/webkit.h>

namespace slidal::webview
{

std::optional<std::string> runtime_version()
{
    return std::to_string(webkit_get_major_version()) + "." +
           std::to_string(webkit_get_minor_version()) + "." +
           std::to_string(webkit_get_micro_version());
}

} // namespace slidal::webview
