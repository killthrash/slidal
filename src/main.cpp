#include "controllers/app-window-controller.h"
#include "app-window.h"
#include <slint.h>
#include <windows.h>
#include <commctrl.h>

namespace {

// 2 * Theme.radius-l (8px), in logical pixels.
constexpr int logical_corner_diameter = 16;

void apply_window_region(HWND hwnd)
{
    RECT r;
    if (!GetWindowRect(hwnd, &r))
        return;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;

    HRGN region;
    if (IsZoomed(hwnd) || IsIconic(hwnd)) {
        region = CreateRectRgn(0, 0, w, h);
    } else {
        const int d = MulDiv(logical_corner_diameter, GetDpiForWindow(hwnd), 96);
        region = CreateRoundRectRgn(0, 0, w + 1, h + 1, d, d);
    }
    // SetWindowRgn takes ownership of the region.
    SetWindowRgn(hwnd, region, TRUE);
}

LRESULT CALLBACK window_subclass_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR,
                                      DWORD_PTR)
{
    if (msg == WM_SIZE)
        apply_window_region(hwnd);
    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

} // namespace

int main(int argc, char **argv)
{
    SetEnvironmentVariableA("SLINT_BACKEND", "winit-skia");

    auto ui = AppWindow::create();
    slidal::AppWindowController logic(ui);

    ui->show();

    slint::invoke_from_event_loop([ui]() {
        HWND hwnd = ui->window().win32_hwnd();
        if (!hwnd)
            return;
        apply_window_region(hwnd);
        SetWindowSubclass(hwnd, window_subclass_proc, 0, 0);
    });

    slint::run_event_loop();
}
