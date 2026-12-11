#pragma once
#include "../common.h"

namespace pc {

// GPU BGRA8 -> NV12 through ID3D11VideoProcessor (the exact path Monect uses
// before handing frames to its Media Foundation encoder).
// Input and output views are created once and reused: the caller feeds a
// stable BGRA texture and picks one of two NV12 slots per frame.
class Nv12Converter {
public:
    ~Nv12Converter();
    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, uint32_t w, uint32_t h);
    void shutdown();

    // Converts src into slot (0 or 1). Returns the NV12 texture or nullptr.
    ID3D11Texture2D* convert(ID3D11Texture2D* src, int slot);

    // Copies an NV12 slot into a CPU buffer (w*h*3/2 bytes) for MFTs that take
    // system memory. Returns false on failure.
    bool readback(int slot, std::vector<uint8_t>& out);

    uint32_t width()  const { return w_; }
    uint32_t height() const { return h_; }
    bool     valid()  const { return vp_ != nullptr; }

private:
    bool build(uint32_t w, uint32_t h);

    ID3D11Device*                   dev_ = nullptr;
    ID3D11DeviceContext*            ctx_ = nullptr;
    ID3D11VideoDevice*              vdev_ = nullptr;
    ID3D11VideoContext*             vctx_ = nullptr;
    ID3D11VideoProcessorEnumerator* en_ = nullptr;
    ID3D11VideoProcessor*           vp_ = nullptr;

    ID3D11Texture2D*                inTex_ = nullptr;    // cached source (pointer identity)
    ID3D11VideoProcessorInputView*  inView_ = nullptr;
    ID3D11Texture2D*                outTex_[2] = { nullptr, nullptr };
    ID3D11VideoProcessorOutputView* outView_[2] = { nullptr, nullptr };
    ID3D11Texture2D*                staging_ = nullptr;

    uint32_t w_ = 0, h_ = 0;
};

} // namespace pc
