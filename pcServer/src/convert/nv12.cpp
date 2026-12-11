#include "nv12.h"
#include "../guids.h"
#include "../util/log.h"

namespace pc {

Nv12Converter::~Nv12Converter() { shutdown(); }

void Nv12Converter::shutdown() {
    for (int i = 0; i < 2; i++) { safeRelease(outView_[i]); safeRelease(outTex_[i]); }
    safeRelease(staging_);
    safeRelease(inView_);
    inTex_ = nullptr; // borrowed, not owned
    safeRelease(vp_);
    safeRelease(en_);
    safeRelease(vctx_);
    safeRelease(vdev_);
}

bool Nv12Converter::init(ID3D11Device* dev, ID3D11DeviceContext* ctx, uint32_t w, uint32_t h) {
    dev_ = dev; ctx_ = ctx;
    return build(w, h);
}

bool Nv12Converter::build(uint32_t w, uint32_t h) {
    w_ = w; h_ = h;
    for (int i = 0; i < 2; i++) { safeRelease(outView_[i]); safeRelease(outTex_[i]); }
    safeRelease(staging_);
    safeRelease(inView_);
    inTex_ = nullptr;
    safeRelease(vp_);
    safeRelease(en_);

    if (!vdev_ && FAILED(dev_->QueryInterface(g::iid_video_device, (void**)&vdev_))) {
        logf("nv12: device has no ID3D11VideoDevice");
        return false;
    }
    if (!vctx_ && FAILED(ctx_->QueryInterface(g::iid_video_context, (void**)&vctx_))) {
        logf("nv12: context has no ID3D11VideoContext");
        return false;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate.Numerator = 60;
    cd.InputFrameRate.Denominator = 1;
    cd.InputWidth = w;
    cd.InputHeight = h;
    cd.OutputFrameRate = cd.InputFrameRate;
    cd.OutputWidth = w;
    cd.OutputHeight = h;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    HRESULT hr = vdev_->CreateVideoProcessorEnumerator(&cd, &en_);
    if (FAILED(hr)) { logf("nv12: CreateVideoProcessorEnumerator hr=0x%08lx", (unsigned long)hr); return false; }

    UINT inFlags = 0, outFlags = 0;
    if (FAILED(en_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &inFlags)) ||
        !(inFlags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) {
        logf("nv12: BGRA8 not accepted as processor input");
        return false;
    }
    if (FAILED(en_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &outFlags)) ||
        !(outFlags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
        logf("nv12: NV12 not accepted as processor output");
        return false;
    }

    hr = vdev_->CreateVideoProcessor(en_, 0, &vp_);
    if (FAILED(hr)) { logf("nv12: CreateVideoProcessor hr=0x%08lx", (unsigned long)hr); return false; }

    // Full-frame output, progressive stream, no frame-rate conversion tricks.
    vctx_->VideoProcessorSetOutputTargetRect(vp_, TRUE, nullptr);
    vctx_->VideoProcessorSetStreamFrameFormat(vp_, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    RECT src{ 0, 0, (LONG)w, (LONG)h };
    vctx_->VideoProcessorSetStreamSourceRect(vp_, 0, TRUE, &src);
    vctx_->VideoProcessorSetStreamDestRect(vp_, 0, TRUE, &src);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;

    for (int i = 0; i < 2; i++) {
        hr = dev_->CreateTexture2D(&td, nullptr, &outTex_[i]);
        if (FAILED(hr)) { logf("nv12: CreateTexture2D(NV12)[%d] hr=0x%08lx", i, (unsigned long)hr); return false; }

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
        ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ovd.Texture2D.MipSlice = 0;
        hr = vdev_->CreateVideoProcessorOutputView(outTex_[i], en_, &ovd, &outView_[i]);
        if (FAILED(hr)) { logf("nv12: CreateVideoProcessorOutputView[%d] hr=0x%08lx", i, (unsigned long)hr); return false; }
    }

    // CPU-visible copy target for encoders that want system memory.
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    hr = dev_->CreateTexture2D(&sd, nullptr, &staging_);
    if (FAILED(hr)) { logf("nv12: CreateTexture2D(staging) hr=0x%08lx", (unsigned long)hr); return false; }

    logf("nv12: %ux%u BGRA8 -> NV12 ready", w, h);
    return true;
}

ID3D11Texture2D* Nv12Converter::convert(ID3D11Texture2D* src, int slot) {
    if (!vp_ || !src) return nullptr;
    if (slot < 0 || slot > 1) slot = 0;

    if (src != inTex_) {
        safeRelease(inView_);
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
        ivd.FourCC = 0;
        ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ivd.Texture2D.ArraySlice = 0;
        if (FAILED(vdev_->CreateVideoProcessorInputView(src, en_, &ivd, &inView_))) {
            logf("nv12: CreateVideoProcessorInputView failed");
            inTex_ = nullptr;
            return nullptr;
        }
        inTex_ = src;
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.OutputIndex = 0;
    stream.InputFrameOrField = 0;
    stream.PastFrames = 0;
    stream.FutureFrames = 0;
    stream.pInputSurface = inView_;

    HRESULT hr = vctx_->VideoProcessorBlt(vp_, outView_[slot], 0, 1, &stream);
    if (FAILED(hr)) { logf("nv12: VideoProcessorBlt hr=0x%08lx", (unsigned long)hr); return nullptr; }
    return outTex_[slot];
}

bool Nv12Converter::readback(int slot, std::vector<uint8_t>& out) {
    if (!outTex_[slot] || !staging_) return false;
    ctx_->CopyResource(staging_, outTex_[slot]);

    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx_->Map(staging_, 0, D3D11_MAP_READ, 0, &m))) return false;

    // NV12 in a MFT sample buffer is tightly packed: Y rows of width, then
    // h/2 interleaved UV rows of width. The mapped GPU resource has a larger
    // RowPitch, so every row is copied individually.
    const size_t luma = (size_t)w_ * h_;
    const size_t chroma = (size_t)w_ * (h_ / 2);
    out.resize(luma + chroma);

    const uint8_t* srcY = (const uint8_t*)m.pData;
    for (uint32_t y = 0; y < h_; y++)
        memcpy(out.data() + (size_t)y * w_, srcY + (size_t)y * m.RowPitch, w_);

    const uint8_t* srcUV = srcY + (size_t)m.RowPitch * h_;
    for (uint32_t y = 0; y < h_ / 2; y++)
        memcpy(out.data() + luma + (size_t)y * w_, srcUV + (size_t)y * m.RowPitch, w_);

    ctx_->Unmap(staging_, 0);
    return true;
}

} // namespace pc
