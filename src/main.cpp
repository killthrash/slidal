#include "controllers/app-window-controller.h"
#include "app-window.h"

int main(int argc, char **argv)
{
    auto ui = AppWindow::create();
    slidal::AppWindowController logic(ui);
    ui->run();
}

#ifdef _WIN32
#include <windows.h>
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return main(0, nullptr); }
#endif
