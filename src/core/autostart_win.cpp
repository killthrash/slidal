#include "core/autostart.h"

#include <windows.h>

#include <string>

namespace slidal::autostart {
namespace {

constexpr wchar_t k_run_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t k_value_name[] = L"slidal";

std::wstring exe_command()
{
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    return L"\"" + std::wstring(path, length) + L"\"";
}

} // namespace

bool enabled()
{
    wchar_t value[MAX_PATH];
    DWORD type = 0;
    DWORD size = sizeof(value);
    const LSTATUS rc = RegGetValueW(HKEY_CURRENT_USER, k_run_key, k_value_name,
                                    RRF_RT_REG_SZ, &type, value, &size);
    return rc == ERROR_SUCCESS && type == REG_SZ;
}

void set_enabled(bool enable)
{
    if (!enable) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, k_run_key, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
            return;
        RegDeleteValueW(key, k_value_name);
        RegCloseKey(key);
        return;
    }

    const std::wstring command = exe_command();
    if (command.empty())
        return;

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, k_run_key, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;

    const DWORD bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    RegSetValueExW(key, k_value_name, 0, REG_SZ,
                   reinterpret_cast<const BYTE *>(command.c_str()), bytes);
    RegCloseKey(key);
}

} // namespace slidal::autostart
