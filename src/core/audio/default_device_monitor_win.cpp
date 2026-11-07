#include "core/audio/default_device_monitor.h"

#include <mmdeviceapi.h>

#include <atomic>
#include <utility>

namespace slidal::audio {
namespace {

class DeviceNotificationClient final : public IMMNotificationClient {
public:
    explicit DeviceNotificationClient(std::function<void()> on_default_changed)
        : on_default_changed_(std::move(on_default_changed))
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ref_count_.fetch_add(1) + 1; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = ref_count_.fetch_sub(1) - 1;
        if (remaining == 0)
            delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR device_id, DWORD new_state) override
    {
        (void)device_id;
        (void)new_state;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR device_id) override
    {
        (void)device_id;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR device_id) override
    {
        (void)device_id;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role,
                                                     LPCWSTR default_device_id) override
    {
        if (flow == eRender && role == eConsole && default_device_id
            && on_default_changed_)
            on_default_changed_();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR device_id,
                                                     const PROPERTYKEY key) override
    {
        (void)device_id;
        (void)key;
        return S_OK;
    }

private:
    std::function<void()> on_default_changed_;
    std::atomic<ULONG> ref_count_{1};
};

class DefaultDeviceMonitorWin final : public DefaultDeviceMonitor {
public:
    explicit DefaultDeviceMonitorWin(std::function<void()> on_default_changed)
        : client_(new DeviceNotificationClient(std::move(on_default_changed)))
    {
        const HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                            __uuidof(IMMDeviceEnumerator),
                                            reinterpret_cast<void **>(&enumerator_));
        if (FAILED(hr))
            return;
        if (FAILED(enumerator_->RegisterEndpointNotificationCallback(client_))) {
            enumerator_->Release();
            enumerator_ = nullptr;
        }
    }

    ~DefaultDeviceMonitorWin() override
    {
        if (!enumerator_)
            return;
        enumerator_->UnregisterEndpointNotificationCallback(client_);
        enumerator_->Release();
        client_->Release();
    }

private:
    IMMDeviceEnumerator *enumerator_{nullptr};
    DeviceNotificationClient *client_;
};

} // namespace

std::unique_ptr<DefaultDeviceMonitor> DefaultDeviceMonitor::create(
    std::function<void()> on_default_changed)
{
    return std::make_unique<DefaultDeviceMonitorWin>(std::move(on_default_changed));
}

} // namespace slidal::audio
