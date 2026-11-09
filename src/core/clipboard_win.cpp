#include "clipboard.h"

#include <windows.h>

#include <cstring>
#include <string>

namespace slidal {

void copy_text_to_clipboard(std::string_view text)
{
    if (text.empty())
        return;

    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0)
        return;

    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);

    if (!OpenClipboard(nullptr))
        return;
    EmptyClipboard();

    const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void *destination = GlobalLock(memory)) {
            std::memcpy(destination, wide.c_str(), bytes);
            GlobalUnlock(memory);
            if (SetClipboardData(CF_UNICODETEXT, memory) != nullptr)
                memory = nullptr;
        }
        if (memory != nullptr)
            GlobalFree(memory);
    }
    CloseClipboard();
}

} // namespace slidal
