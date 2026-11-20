#include "clipboard.h"

#include <windows.h>

#include <limits>

namespace slidal {

bool copy_text_to_clipboard(void *native_window, std::string_view text)
{
    if (!native_window || text.empty() || text.size() > (std::numeric_limits<int>::max)())
        return false;

    const int input_length = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), input_length, nullptr, 0);
    if (length <= 0)
        return false;

    const auto bytes = (static_cast<std::size_t>(length) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory)
        return false;

    auto *destination = static_cast<wchar_t *>(GlobalLock(memory));
    if (!destination) {
        GlobalFree(memory);
        return false;
    }
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), input_length,
                                            destination, length);
    destination[length] = L'\0';
    GlobalUnlock(memory);

    bool copied = false;
    if (written == length && OpenClipboard(static_cast<HWND>(native_window))) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        CloseClipboard();
    }
    if (!copied)
        GlobalFree(memory);
    return copied;
}

} // namespace slidal
