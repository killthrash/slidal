#include "video_engine.h"

#include "frame_swizzle.h"

#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <wrl/client.h>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>

namespace slidal::video {

namespace {

using Microsoft::WRL::ComPtr;

class EngineNotify : public IMFMediaEngineNotify {
public:
    EngineNotify(std::function<void()> on_ended, std::function<void(std::string)> on_error)
        : on_ended_(std::move(on_ended)), on_error_(std::move(on_error))
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEngineNotify)) {
            *out = static_cast<IMFMediaEngineNotify *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++ref_;
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --ref_;
        if (left == 0)
            delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR param1, DWORD param2) override
    {
        (void)param2;
        if (event == MF_MEDIA_ENGINE_EVENT_ENDED) {
            if (auto on_ended = on_ended_)
                on_ended();
        } else if (event == MF_MEDIA_ENGINE_EVENT_ERROR) {
            const auto code = static_cast<MF_MEDIA_ENGINE_ERR>(param1);
            const char *name = "unknown";
            switch (code) {
            case MF_MEDIA_ENGINE_ERR_ABORTED: name = "aborted"; break;
            case MF_MEDIA_ENGINE_ERR_NETWORK: name = "network"; break;
            case MF_MEDIA_ENGINE_ERR_DECODE: name = "decode"; break;
            case MF_MEDIA_ENGINE_ERR_SRC_NOT_SUPPORTED: name = "source not supported"; break;
            case MF_MEDIA_ENGINE_ERR_ENCRYPTED: name = "encrypted"; break;
            default: break;
            }
            if (auto on_error = on_error_)
                on_error_(std::string("Video playback failed: ") + name);
        }
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    std::function<void()> on_ended_;
    std::function<void(std::string)> on_error_;
};

VideoEngine::Frame build_frame(const D3D11_MAPPED_SUBRESOURCE &mapped, unsigned char *pixels,
                               std::size_t size, UINT width, UINT height, UINT source_width,
                               UINT source_height)
{
    VideoEngine::Frame frame;
    frame.width = width;
    frame.height = height;
    frame.source_width = source_width;
    frame.source_height = source_height;
    frame.rgba = pixels;
    frame.rgba_size = size;
    swizzle_rows(static_cast<const unsigned char *>(mapped.pData), mapped.RowPitch, pixels,
                 width, height);
    return frame;
}

} // namespace

struct VideoEngine::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IMFDXGIDeviceManager> device_manager;
    ComPtr<IMFMediaEngine> engine;
    ComPtr<ID3D11Texture2D> target;
    ComPtr<ID3D11Texture2D> staging;
    UINT frame_width{0};
    UINT frame_height{0};
    bool pending{false};
    UINT pending_width{0};
    UINT pending_height{0};
    UINT pending_source_width{0};
    UINT pending_source_height{0};
    std::unique_ptr<unsigned char[]> pixels;
    std::size_t pixels_capacity{0};
    std::atomic<State> state{State::stopped};
    std::atomic<bool> failed{false};
    std::mutex error_mutex;
    std::string error;
    std::function<void()> on_ended;
    UINT reset_token{0};

    void set_error(std::string message)
    {
        {
            std::lock_guard lock(error_mutex);
            error = std::move(message);
        }
        failed = true;
    }
};

VideoEngine::VideoEngine()
    : impl_(std::make_unique<Impl>())
{
}

VideoEngine::~VideoEngine()
{
    const bool mf_started = impl_->engine != nullptr;
    if (impl_->engine)
        impl_->engine->Shutdown();
    impl_->engine.Reset();
    impl_->device_manager.Reset();
    impl_->device.Reset();
    if (mf_started)
        MFShutdown();
}

bool VideoEngine::load(const std::string &url)
{
    impl_->failed = false;
    {
        std::lock_guard lock(impl_->error_mutex);
        impl_->error.clear();
    }
    impl_->target.Reset();
    impl_->staging.Reset();
    impl_->frame_width = 0;
    impl_->frame_height = 0;
    impl_->pending = false;
    impl_->pending_width = 0;
    impl_->pending_height = 0;
    impl_->pending_source_width = 0;
    impl_->pending_source_height = 0;

    if (!impl_->engine) {
        HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
        if (FAILED(hr)) {
            impl_->set_error("Media Foundation init failed");
            return false;
        }

        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                               D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               nullptr, 0, D3D11_SDK_VERSION, &impl_->device, nullptr,
                               &impl_->context);
        if (FAILED(hr)) {
            impl_->set_error("Direct3D device creation failed");
            MFShutdown();
            return false;
        }
        ComPtr<ID3D11Multithread> multithread;
        if (SUCCEEDED(impl_->context.As(&multithread)))
            multithread->SetMultithreadProtected(TRUE);

        hr = MFCreateDXGIDeviceManager(&impl_->reset_token, &impl_->device_manager);
        if (SUCCEEDED(hr))
            hr = impl_->device_manager->ResetDevice(impl_->device.Get(), impl_->reset_token);
        if (FAILED(hr)) {
            impl_->set_error("DXGI device manager failed");
            MFShutdown();
            return false;
        }

        ComPtr<IMFAttributes> attributes;
        MFCreateAttributes(&attributes, 4);
        attributes->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, impl_->device_manager.Get());
        ComPtr<EngineNotify> notify;
        notify.Attach(new EngineNotify(
            [this] {
                impl_->state = State::stopped;
                if (impl_->on_ended)
                    impl_->on_ended();
            },
            [this](std::string message) { impl_->set_error(std::move(message)); }));
        attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get());
        attributes->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);

        ComPtr<IMFMediaEngineClassFactory> factory;
        hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory));
        if (FAILED(hr)
            || FAILED(factory->CreateInstance(0, attributes.Get(), &impl_->engine))) {
            impl_->set_error("Media engine creation failed");
            MFShutdown();
            return false;
        }
    }

    const std::wstring wide_url(url.begin(), url.end());
    const BSTR source = SysAllocString(wide_url.c_str());
    const HRESULT hr = impl_->engine->SetSource(source);
    SysFreeString(source);
    if (FAILED(hr)) {
        impl_->set_error("Video source rejected");
        return false;
    }

    impl_->engine->Play();
    impl_->state = State::playing;
    return true;
}

void VideoEngine::play()
{
    if (impl_->engine && impl_->state != State::playing) {
        impl_->engine->Play();
        impl_->state = State::playing;
    }
}

void VideoEngine::pause()
{
    if (impl_->engine && impl_->state == State::playing) {
        impl_->engine->Pause();
        impl_->state = State::paused;
    }
}

void VideoEngine::seek_ms(std::uint64_t milliseconds)
{
    if (impl_->engine)
        impl_->engine->SetCurrentTime(static_cast<double>(milliseconds) / 1000.0);
}

void VideoEngine::set_volume(int percent)
{
    if (impl_->engine)
        impl_->engine->SetVolume(std::clamp(percent, 0, 100) / 100.0);
}

void VideoEngine::set_muted(bool muted)
{
    if (impl_->engine)
        impl_->engine->SetMuted(muted ? TRUE : FALSE);
}

std::uint64_t VideoEngine::position_ms() const
{
    if (!impl_->engine)
        return 0;
    return static_cast<std::uint64_t>(impl_->engine->GetCurrentTime() * 1000.0);
}

std::uint64_t VideoEngine::duration_ms() const
{
    if (!impl_->engine)
        return 0;
    const double duration = impl_->engine->GetDuration();
    if (duration < 0 || std::isnan(duration))
        return 0;
    return static_cast<std::uint64_t>(duration * 1000.0);
}

VideoEngine::State VideoEngine::state() const
{
    return impl_->state;
}

bool VideoEngine::failed() const
{
    return impl_->failed;
}

std::string VideoEngine::error() const
{
    std::lock_guard lock(impl_->error_mutex);
    return impl_->error;
}

std::optional<VideoEngine::Frame> VideoEngine::render_frame(std::uint32_t display_width,
                                                            std::uint32_t display_height)
{
    if (!impl_->engine || impl_->failed)
        return std::nullopt;

    DWORD width = 0;
    DWORD height = 0;
    impl_->engine->GetNativeVideoSize(&width, &height);
    if (width == 0 || height == 0)
        return std::nullopt;

    const auto target_size = output_size(width, height, display_width, display_height);
    const UINT output_width = target_size.first;
    const UINT output_height = target_size.second;

    std::optional<Frame> frame;
    if (impl_->pending) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = impl_->context->Map(impl_->staging.Get(), 0, D3D11_MAP_READ,
                                         D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
            hr = impl_->context->Map(impl_->staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        impl_->pending = false;
        if (SUCCEEDED(hr)) {
            const std::size_t frame_size =
                static_cast<std::size_t>(impl_->pending_width) * impl_->pending_height * 4;
            if (impl_->pixels_capacity < frame_size) {
                impl_->pixels = std::make_unique_for_overwrite<unsigned char[]>(frame_size);
                impl_->pixels_capacity = frame_size;
            }
            frame = build_frame(mapped, impl_->pixels.get(), frame_size, impl_->pending_width,
                                impl_->pending_height, impl_->pending_source_width,
                                impl_->pending_source_height);
            impl_->context->Unmap(impl_->staging.Get(), 0);
        }
    }

    if (!impl_->target || output_width != impl_->frame_width
        || output_height != impl_->frame_height) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = output_width;
        desc.Height = output_height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(impl_->device->CreateTexture2D(&desc, nullptr, &impl_->target)))
            return frame;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(impl_->device->CreateTexture2D(&desc, nullptr, &impl_->staging))) {
            impl_->target.Reset();
            return frame;
        }
        impl_->frame_width = output_width;
        impl_->frame_height = output_height;
    }

    LONGLONG pts = 0;
    if (impl_->engine->OnVideoStreamTick(&pts) == S_OK) {
        const RECT dst{0, 0, static_cast<LONG>(output_width), static_cast<LONG>(output_height)};
        const MFARGB border{0, 0, 0, 255};
        if (SUCCEEDED(
                impl_->engine->TransferVideoFrame(impl_->target.Get(), nullptr, &dst, &border))) {
            impl_->context->CopyResource(impl_->staging.Get(), impl_->target.Get());
            impl_->context->Flush();
            impl_->pending = true;
            impl_->pending_width = output_width;
            impl_->pending_height = output_height;
            impl_->pending_source_width = width;
            impl_->pending_source_height = height;
        }
    }
    return frame;
}

void VideoEngine::set_on_ended(std::function<void()> on_ended)
{
    impl_->on_ended = std::move(on_ended);
}

} // namespace slidal::video
