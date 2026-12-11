#pragma once
#include "../common.h"
#include "../convert/nv12.h"

namespace pc {

// Media Foundation H.264/HEVC encoder.
//
// Three feed paths, chosen automatically:
//   GpuHardware  hardware MFT + IMFDXGIDeviceManager, NV12 D3D11 surfaces
//                handed over zero-copy (the path Monect uses)
//   CpuHardware  hardware MFT fed system-memory NV12
//   CpuSoftware  Microsoft software H.264 MFT fed system-memory NV12
//
// Async MFTs are unlocked and driven by their event queue; synchronous MFTs
// are driven by a fixed 1/fps tick.
class MftEncoder {
public:
    enum class Path { GpuHardware, CpuHardware, CpuSoftware };

    // Returns false when the desktop is unchanged; w/h report the live size.
    using CaptureCb = std::function<bool(ID3D11Texture2D** bgraTex, int64_t* ptsUs,
                                         uint32_t* w, uint32_t* h)>;
    using OutputCb  = std::function<void(const uint8_t* data, uint32_t size)>;
    using CsdCb     = std::function<void(const uint8_t* data, uint32_t size, int codec)>;

    struct Config {
        uint32_t w = 1920, h = 1080;
        uint32_t fps = 60;
        uint32_t keyintSec = 2;
        uint32_t bitrate = 0;
        int      codec = 0;           // 0 = H.264, 1 = HEVC
        bool     allowHardware = true;
    };

    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Config& cfg);

    // Blocks until stop() or until the capture size changes.
    // Returns true on a clean stop, false if the pipeline needs a rebuild.
    bool run(CaptureCb capture, OutputCb onOutput, CsdCb onCsd);

    void stop();
    void forceKeyframe();

    Path     path() const { return path_; }
    uint32_t width() const { return cfg_.w; }
    uint32_t height() const { return cfg_.h; }
    void     shutdown();

private:
    bool open();
    bool probe(bool wantHardware);
    void teardownProbe();
    void close();
    bool configureTypes();
    bool applyCodecApi();
    void loopAsync();
    void loopSync();
    bool feedOne();
    bool submitGpu(ID3D11Texture2D* tex, int64_t ptsUs);
    bool submitCpu(const uint8_t* data, size_t size, int64_t ptsUs);
    void drainOutput(bool flush);
    bool handleStreamChange();
    void emit(const uint8_t* data, uint32_t size);

    struct Config cfg_{};
    Path   path_ = Path::CpuSoftware;
    bool   async_ = false;
    bool   useD3D_ = false;
    bool   hw_ = false;
    bool   d3dManagerReady_ = false;

    ID3D11Device*        dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    Nv12Converter        conv_;

    IMFTransform*         transform_ = nullptr;
    IMFMediaEventGenerator* events_ = nullptr;
    ICodecAPI*            codecApi_ = nullptr;
    IMFDXGIDeviceManager* devMgr_ = nullptr;

    DWORD inStream_ = 0, outStream_ = 0;
    IMFSample* inSample_ = nullptr;     // CPU path, reused
    IMFMediaBuffer* inBuffer_ = nullptr;
    IMFSample* outSample_ = nullptr;    // used when the MFT allocates nothing
    IMFMediaBuffer* outBuffer_ = nullptr;
    bool  mftAllocatesOutput_ = false;
    DWORD outBufferSize_ = 0;

    CaptureCb capture_;
    OutputCb  onOutput_;
    CsdCb     onCsd_;

    std::vector<uint8_t> cpuNv12_;
    std::vector<uint8_t> csd_;          // cached SPS/PPS, resent before each IDR
    bool                 csdDirty_ = false;
    ID3D11Texture2D* lastTex_ = nullptr;
    int64_t lastPts_ = 0;
    int slot_ = 0;
    int64_t frameIndex_ = 0;

    std::atomic<bool> quit_{false};
    std::atomic<bool> wantKey_{false};
    bool forceKeySeen_ = false;
    bool sizeChanged_ = false;
};

} // namespace pc
