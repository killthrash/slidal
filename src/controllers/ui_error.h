#pragma once

#include "app-window.h"
#include "core/settings/languages.h"

#include <string_view>

namespace slidal
{

inline slint::SharedString ui_error(const slint::ComponentHandle<AppWindow> &window,
                                    std::string_view details, slint::SharedString message)
{
    if (!details.empty() && window->global<SettingsView>().get_language_index() == language_index("en"))
        return slint::SharedString{details};
    return message;
}

} // namespace slidal
