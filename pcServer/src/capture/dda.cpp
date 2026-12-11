#include "dda.h"
#include "../guids.h"
#include "../util/log.h"

#include <dxgi1_6.h>

namespace pc {

static const GUID iid_factory1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
static const GUID iid_adapter1 = { 0x29038f61, 0x3839, 0x4626, { 0x91, 0xfd, 0x08, 0x68, 0x79, 0x01, 0x1a, 0x05 } };

std::vector<MonitorInfo> enumerateMonitors() {
    std::vector<MonitorInfo> out;
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(iid_factory1, (void**)&factory))) return out;

    int idx = 0;
    for (UINT a = 0;; a++) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        for (UINT o = 0;; o++) {
            IDXGIOutput* output = nullptr;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od{};
            if (SUCCEEDED(output->GetDesc(&od))) {
                MonitorInfo mi{};
                mi.index = idx++;
                mi.rect = { od.DesktopCoordinates.left, od.DesktopCoordinates.top,
                            od.DesktopCoordinates.right, od.DesktopCoordinates.bottom };
                mi.primary = (od.DesktopCoordinates.left == 0 && od.DesktopCoordinates.top == 0 &&
                              od.DesktopCoordinates.right == GetSystemMetrics(SM_CXSCREEN));
                WideCharToMultiByte(CP_UTF8, 0, od.DeviceName, -1, mi.name, sizeof(mi.name), nullptr, nullptr);
                out.push_back(mi);
            }
            output->Release();
        }
        adapter->Release();
    }
    factory->Release();
    return out;
}

DdaCapture::~DdaCapture() { shutdown(); }

bool DdaCapture::createDeviceForMonitor(int monitorIndex) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(iid_factory1, (void**)&factory))) {
        logf("dda: CreateDXGIFactory1 failed");
        return false;
    }

    int idx = 0;
    IDXGIAdapter1* target = nullptr;
    for (UINT a = 0;; a++) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        bool found = false;
        for (UINT o = 0;; o++) {
            IDXGIOutput* output = nullptr;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            if (idx == monitorIndex) {
                DXGI_OUTPUT_DESC od{};
                if (SUCCEEDED(output->GetDesc(&od))) {
                    rect_ = { od.DesktopCoordinates.left, od.DesktopCoordinates.top,
                              od.DesktopCoordinates.right, od.DesktopCoordinates.bottom };
                    WideCharToMultiByte(CP_UTF8, 0, od.DeviceName, -1, adapterName_, sizeof(adapterName_), nullptr, nullptr);
                }
                found = true;
            }
            idx++;
            output->Release();
            if (found) break;
        }
        if (found) { target = adapter; break; }
        adapter->Release();
    }
    factory->Release();

    if (!target) {
        logf("dda: monitor %d not found (%d outputs total)", monitorIndex, idx);
        return false;
    }
    adapter_ = target;

    DXGI_ADAPTER_DESC1 ad{};
    adapter_->GetDesc1(&ad);
    char name[128] = "?";
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof(name), nullptr, nullptr);
    logf("dda: adapter '%s' vram=%llu MB", name, (unsigned long long)(ad.DedicatedVideoMemory / (1024 * 1024)));

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                   D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got{};

    HRESULT hr = D3D11CreateDevice(adapter_, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                                   (UINT)(sizeof(levels) / sizeof(levels[0])), D3D11_SDK_VERSION,
                                   &dev_, &got, &ctx_);
    if (hr == E_INVALIDARG) {
        // 11.1 runtime not present: retry without it
        hr = D3D11CreateDevice(adapter_, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, &levels[1],
                               (UINT)(sizeof(levels) / sizeof(levels[0]) - 1), D3D11_SDK_VERSION,
                               &dev_, &got, &ctx_);
    }
    if (FAILED(hr)) {
        logf("dda: D3D11CreateDevice failed hr=0x%08lx", (unsigned long)hr);
        safeRelease(adapter_);
        return false;
    }
    w_ = (uint32_t)(rect_.r - rect_.l);
    h_ = (uint32_t)(rect_.b - rect_.t);
    return true;
}

bool DdaCapture::createDuplication() {
    IDXGIDevice* dxgiDev = nullptr;
    if (FAILED(dev_->QueryInterface(g::iid_dxgi_device, (void**)&dxgiDev))) {
        logf("dda: QI IDXGIDevice failed");
        return false;
    }
    IDXGIAdapter* adapter = nullptr;
    dxgiDev->GetAdapter(&adapter);
    dxgiDev->Release();

    IDXGIOutput* out = nullptr;
    HRESULT hr = adapter->EnumOutputs((UINT)monitor_, &out);
    safeRelease(adapter);
    if (FAILED(hr)) {
        // monitor ordering on the device adapter can differ from the global
        // enumeration; fall back to output 0 of this adapter.
        logf("dda: EnumOutputs(%d) failed hr=0x%08lx, using output 0", monitor_, (unsigned long)hr);
        adapter = nullptr;
        dxgiDev = nullptr;
        if (SUCCEEDED(dev_->QueryInterface(g::iid_dxgi_device, (void**)&dxgiDev))) {
            dxgiDev->GetAdapter(&adapter);
            dxgiDev->Release();
            if (adapter) { adapter->EnumOutputs(0, &out); adapter->Release(); }
        }
        if (!out) return false;
    }

    IDXGIOutput1* out1 = nullptr;
    hr = out->QueryInterface(g::iid_dxgi_output1, (void**)&out1);
    out->Release();
    if (FAILED(hr)) {
        logf("dda: QI IDXGIOutput1 failed hr=0x%08lx", (unsigned long)hr);
        return false;
    }

    hr = out1->DuplicateOutput(dev_, &dup_);
    out1->Release();
    if (FAILED(hr)) {
        logf("dda: DuplicateOutput failed hr=0x%08lx", (unsigned long)hr);
        return false;
    }

    // Stable GPU-side copy target. VP input views need a render-target capable
    // surface, and a texturing resource is cheap; DDA hands us a different
    // surface each frame so we copy once per frame into this one.
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w_; td.Height = h_; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    hr = dev_->CreateTexture2D(&td, nullptr, &bgra_);
    if (FAILED(hr)) {
        logf("dda: CreateTexture2D(BGRA) failed hr=0x%08lx", (unsigned long)hr);
        return false;
    }
    return true;
}

bool DdaCapture::init(int monitorIndex) {
    monitor_ = monitorIndex;
    if (!createDeviceForMonitor(monitorIndex)) return false;
    if (!createDuplication()) return false;
    logf("dda: %ux%u @ (%d,%d) monitor %d '%s'", w_, h_, rect_.l, rect_.t, monitorIndex, adapterName_);
    return true;
}

bool DdaCapture::reinit() {
    if (frameHeld_) { releaseFrame(); }
    safeRelease(dup_);
    safeRelease(bgra_);
    safeRelease(frame_);
    return createDuplication();
}

void DdaCapture::shutdown() {
    if (frameHeld_) { dup_->ReleaseFrame(); frameHeld_ = false; }
    safeRelease(frame_);
    safeRelease(bgra_);
    safeRelease(dup_);
    safeRelease(ctx_);
    safeRelease(dev_);
    safeRelease(adapter_);
}

HRESULT DdaCapture::acquire(ID3D11Texture2D** outTex, DXGI_OUTDUPL_FRAME_INFO* info, UINT timeoutMs) {
    if (!dup_) return DXGI_ERROR_INVALID_CALL;
    if (frameHeld_) releaseFrame();

    IDXGIResource* res = nullptr;
    HRESULT hr = dup_->AcquireNextFrame(timeoutMs, info, &res);
    if (FAILED(hr)) return hr;

    ID3D11Texture2D* src = nullptr;
    hr = res->QueryInterface(g::iid_texture2d, (void**)&src);
    res->Release();
    if (FAILED(hr)) { dup_->ReleaseFrame(); return hr; }

    // A frame with zero accumulated lines is a cursor-only update; the desktop
    // image is unchanged, so reuse the previous copy.
    if (info->AccumulatedFrames == 0 && info->LastPresentTime.QuadPart == 0) {
        src->Release();
        if (outTex) *outTex = bgra_;
        frameHeld_ = true;
        return S_OK;
    }

    ctx_->CopyResource(bgra_, src);
    src->Release();
    frameHeld_ = true;
    if (outTex) *outTex = bgra_;
    return S_OK;
}

void DdaCapture::releaseFrame() {
    if (dup_ && frameHeld_) dup_->ReleaseFrame();
    frameHeld_ = false;
}

} // namespace pc
