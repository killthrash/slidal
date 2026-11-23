#include "clipboard.h"

#include <cstddef>

extern "C" int slidal_clipboard_set_text(const char *text, std::size_t size);

namespace slidal
{

bool copy_text_to_clipboard(void *, std::string_view text)
{
    return !text.empty() && slidal_clipboard_set_text(text.data(), text.size()) != 0;
}

} // namespace slidal
