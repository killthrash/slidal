#pragma once

#include <string_view>

namespace slidal
{

[[nodiscard]] bool copy_text_to_clipboard(void *native_window, std::string_view text);

} // namespace slidal
