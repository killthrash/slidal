#include "core/webview_runtime.h"

#include <windows.h>

#include <string>

extern "C" HRESULT __stdcall GetAvailableCoreWebView2BrowserVersionString(const wchar_t *browser_executable_folder,
                                                                          wchar_t **version_info);

namespace slidal::webview {

namespace {

std::string utf8_from_wide(const wchar_t *wide)
{
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};

    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, result.data(), size, nullptr, nullptr);
    result.resize(static_cast<std::size_t>(size - 1));
    return result;
}

} // namespace

std::optional<std::string> runtime_version()
{
    wchar_t *version = nullptr;
    if (FAILED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) || !version)
        return std::nullopt;

    const std::string result = utf8_from_wide(version);
    CoTaskMemFree(version);
    return result;
}

} // namespace slidal::webview
