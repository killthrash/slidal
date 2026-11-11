#include "core/single_instance.h"

#include <windows.h>

#include <cstdio>
#include <thread>
#include <utility>

namespace slidal::single_instance {
namespace {

constexpr int k_connect_attempts = 50;
constexpr DWORD k_connect_retry_ms = 20;

std::wstring pipe_name()
{
    char user[256] = {};
    DWORD size = 256;
    if (!GetUserNameA(user, &size))
        user[0] = '\0';
    wchar_t name[128] = {};
    swprintf_s(name, L"\\\\.\\pipe\\slidal-%016llx", detail::fnv1a(user));
    return name;
}

bool forward_frame(const std::wstring &name, const std::string &frame)
{
    for (int attempt = 0; attempt < k_connect_attempts; ++attempt) {
        const HANDLE file = CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(file, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr);
            CloseHandle(file);
            return true;
        }
        if (GetLastError() == ERROR_PIPE_BUSY)
            WaitNamedPipeW(name.c_str(), k_connect_retry_ms * 2);
        else
            Sleep(k_connect_retry_ms);
    }
    return false;
}

} // namespace

void raise_native_window(void *native_window)
{
    const HWND hwnd = static_cast<HWND>(native_window);
    if (!hwnd)
        return;
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    else
        ShowWindow(hwnd, SW_SHOW);
    // Windows blocks focus steals from background processes; borrowing the
    // foreground thread's input queue makes SetForegroundWindow stick.
    const DWORD foreground_thread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const DWORD current_thread = GetCurrentThreadId();
    const bool attached = foreground_thread && foreground_thread != current_thread
                          && AttachThreadInput(current_thread, foreground_thread, TRUE);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (attached)
        AttachThreadInput(current_thread, foreground_thread, FALSE);
}

struct Guard::Impl {
    HANDLE pipe{nullptr};
    HANDLE stop{nullptr};
    HANDLE io_event{nullptr};
    OVERLAPPED ov{};
    std::thread listener;
};

Guard::Guard(std::vector<std::string> args, RemoteArgsHandler on_remote_args)
{
    const std::wstring name = pipe_name();
    const HANDLE pipe = CreateNamedPipeW(name.c_str(),
                                         PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE
                                             | FILE_FLAG_OVERLAPPED,
                                         PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT
                                             | PIPE_REJECT_REMOTE_CLIENTS,
                                         1,
                                         4096,
                                         4096,
                                         0,
                                         nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        primary_ = !forward_frame(name, detail::encode_args(args));
        return;
    }

    impl_ = std::make_unique<Impl>();
    impl_->pipe = pipe;
    impl_->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl_->io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    primary_ = true;
    if (!impl_->stop || !impl_->io_event)
        return;

    impl_->listener = std::thread(
        [impl = impl_.get(), handler = std::move(on_remote_args)]
        {
            for (;;) {
                impl->ov = {};
                impl->ov.hEvent = impl->io_event;
                if (!ConnectNamedPipe(impl->pipe, &impl->ov)
                    && GetLastError() == ERROR_IO_PENDING) {
                    const HANDLE waits[] = {impl->io_event, impl->stop};
                    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0)
                        return;
                }

                std::string data;
                for (;;) {
                    char chunk[4096];
                    DWORD got = 0;
                    impl->ov = {};
                    impl->ov.hEvent = impl->io_event;
                    const BOOL reading = ReadFile(impl->pipe, chunk, sizeof(chunk), nullptr, &impl->ov);
                    if (!reading) {
                        const DWORD error = GetLastError();
                        if (error != ERROR_IO_PENDING)
                            break;
                    }
                    const HANDLE waits[] = {impl->io_event, impl->stop};
                    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0)
                        return;
                    if (!GetOverlappedResult(impl->pipe, &impl->ov, &got, FALSE))
                        break;
                    if (got == 0)
                        break;
                    data.append(chunk, got);
                    if (data.size() > k_max_message_bytes)
                        break;
                }

                if (auto args = detail::decode_args(data))
                    handler(std::move(*args));
                DisconnectNamedPipe(impl->pipe);
            }
        });
}

Guard::~Guard()
{
    if (!impl_)
        return;
    if (impl_->listener.joinable()) {
        SetEvent(impl_->stop);
        impl_->listener.join();
    }
    if (impl_->pipe)
        CloseHandle(impl_->pipe);
    if (impl_->stop)
        CloseHandle(impl_->stop);
    if (impl_->io_event)
        CloseHandle(impl_->io_event);
}

} // namespace slidal::single_instance
