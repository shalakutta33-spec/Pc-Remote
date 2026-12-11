#pragma once
#include "../common.h"

namespace pc {

struct MonitorInfo {
    int32_t index;
    Rect    rect;
    bool    primary;
    char    name[128];
};

// Enumerate every desktop output across every adapter (index order matches
// DXGI_OUTPUT_DESC order used by DDA monitor selection).
std::vector<MonitorInfo> enumerateMonitors();

// DXGI Desktop Duplication. Owns its D3D11 device (created on the adapter that
// drives the selected monitor, with BGRA support required by DuplicateOutput).
class DdaCapture {
public:
    DdaCapture() = default;
    ~DdaCapture();
    DdaCapture(const DdaCapture&) = delete;
    DdaCapture& operator=(const DdaCapture&) = delete;

    bool init(int monitorIndex);
    void shutdown();

    // Blocks up to timeoutMs for a new desktop frame.
    //   S_OK                -> new frame in *outTex (owned by the capture object)
    //   DXGI_ERROR_WAIT_TIMEOUT-> nothing changed
    //   other failure       -> duplication lost, call reinit()
    HRESULT acquire(ID3D11Texture2D** outTex, DXGI_OUTDUPL_FRAME_INFO* info, UINT timeoutMs);
    void    releaseFrame();

    bool reinit();

    ID3D11Device*        device()  const { return dev_; }
    ID3D11DeviceContext* context() const { return ctx_; }
    uint32_t width()  const { return w_; }
    uint32_t height() const { return h_; }
    Rect     rect()   const { return rect_; }
    int      monitor() const { return monitor_; }
    const char* adapterName() const { return adapterName_; }

private:
    bool createDeviceForMonitor(int monitorIndex);
    bool createDuplication();

    ID3D11Device*           dev_ = nullptr;
    ID3D11DeviceContext*    ctx_ = nullptr;
    IDXGIOutputDuplication* dup_ = nullptr;
    ID3D11Texture2D*        frame_ = nullptr;   // last acquired DDA texture
    ID3D11Texture2D*        bgra_  = nullptr;   // stable copy target (GPU)
    IDXGIAdapter1*          adapter_ = nullptr;
    uint32_t w_ = 0, h_ = 0;
    Rect     rect_{};
    int      monitor_ = 0;
    char     adapterName_[128] = "?";
    bool     frameHeld_ = false;
};

} // namespace pc
