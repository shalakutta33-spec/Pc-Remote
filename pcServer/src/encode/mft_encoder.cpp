#include "mft_encoder.h"
#include "../guids.h"
#include "../util/log.h"

#include <mferror.h>

// mingw's mferror.h omits the async-MFT "keep going" code and its enum lacks
// MFT_ENUM_FLAG_SOFTWARE; both are defined here so the code is portable.
#ifndef MF_E_TRANSFORM_ASYNC_MORE_DATA
#define MF_E_TRANSFORM_ASYNC_MORE_DATA _HRESULT_TYPEDEF_(0xc00d6d7c)
#endif
static const UINT32 kEnumSoftwareOnly = (UINT32)(MFT_ENUM_FLAG_ALL & ~MFT_ENUM_FLAG_HARDWARE);

namespace pc {

// ---------------------------------------------------------------- Annex B --

struct NalRef { const uint8_t* p = nullptr; uint32_t size = 0; int type = 0; };

// Split an Annex-B buffer into NAL units. Handles both 00 00 01 and
// 00 00 00 01 start codes by scanning and skipping runs of zeros before the
// 0x01 byte, and strips trailing zero bytes that belong to the next code.
static void splitNals(const uint8_t* d, size_t n, std::vector<NalRef>& out, bool hevc) {
    out.clear();
    size_t i = 0;
    size_t hdr = SIZE_MAX;

    auto push = [&](size_t end) {
        if (hdr == SIZE_MAX || hdr >= n) return;
        while (end > hdr && d[end - 1] == 0) end--;
        if (end <= hdr) return;
        NalRef r;
        r.p = d + hdr;
        r.size = (uint32_t)(end - hdr);
        r.type = hevc ? ((d[hdr] >> 1) & 0x3F) : (d[hdr] & 0x1F);
        out.push_back(r);
    };

    while (i + 3 <= n) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            push(i);
            i += 3;
            hdr = i;
        } else {
            i++;
        }
    }
    push(n);
}

static bool isKeyNal(int type, bool hevc) {
    if (hevc) return type >= 16 && type <= 21;
    return type == 5;
}

static void appendStartCode(std::vector<uint8_t>& v) {
    v.push_back(0); v.push_back(0); v.push_back(0); v.push_back(1);
}

// --------------------------------------------------------------- lifecycle --

bool MftEncoder::init(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Config& cfg) {
    dev_ = dev; ctx_ = ctx; cfg_ = cfg;
    if (cfg_.bitrate == 0) {
        // Monect's formula is 60 x pixels, which is ~79 Mbps at 1280x1024 and
        // ~124 Mbps at 1080p. That is LAN/USB territory and the CBR filler NALs
        // make it worse, so cap the default and let --bitrate override it.
        uint64_t want = 60ull * cfg_.w * cfg_.h;
        const uint64_t cap = 25'000'000ull;
        cfg_.bitrate = (uint32_t)(want > cap ? cap : want);
    }
    if (!conv_.init(dev_, ctx_, cfg_.w, cfg_.h)) {
        logf("enc: GPU BGRA->NV12 converter unavailable");
        return false;
    }
    return true;
}

void MftEncoder::stop() { quit_.store(true); }
void MftEncoder::forceKeyframe() { wantKey_.store(true); }

void MftEncoder::shutdown() {
    close();
    conv_.shutdown();
}

bool MftEncoder::probe(bool wantHardware) {
    hw_ = wantHardware;
    MFT_REGISTER_TYPE_INFO inType{ MFMediaType_Video, MFVideoFormat_NV12 };
    MFT_REGISTER_TYPE_INFO outType{ MFMediaType_Video, cfg_.codec ? MFVideoFormat_HEVC : MFVideoFormat_H264 };

    const UINT32 flags = wantHardware
        ? (MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)
        : (kEnumSoftwareOnly | MFT_ENUM_FLAG_SORTANDFILTER);

    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, &inType, &outType, &acts, &count);
    if (FAILED(hr) || count == 0) {
        logf("enc: no %s %s encoder MFT hr=0x%08lx", wantHardware ? "hardware" : "software",
             cfg_.codec ? "HEVC" : "H.264", (unsigned long)hr);
        if (acts) CoTaskMemFree(acts);
        return false;
    }

    wchar_t nameW[128] = L"?";
    UINT32 nameLen = 0;
    acts[0]->GetString(MFT_FRIENDLY_NAME_Attribute, nameW, 128, &nameLen);
    char nameA[256] = {0};
    WideCharToMultiByte(CP_UTF8, 0, nameW, -1, nameA, sizeof nameA, nullptr, nullptr);

    hr = acts[0]->ActivateObject(g::iid_transform, (void**)&transform_);
    for (UINT32 i = 0; i < count; i++) acts[i]->Release();
    CoTaskMemFree(acts);
    if (FAILED(hr) || !transform_) {
        logf("enc: '%s' ActivateObject hr=0x%08lx", nameA, (unsigned long)hr);
        transform_ = nullptr;
        return false;
    }
    logf("enc: activated '%s'", nameA);

    async_ = useD3D_ = d3dManagerReady_ = false;

    // Audio/video encoders are commonly async MFTs; they must be unlocked
    // before any type negotiation.
    IMFAttributes* attrs = nullptr;
    if (SUCCEEDED(transform_->GetAttributes(&attrs)) && attrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            async_ = true;
        }
        UINT32 d3dAware = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3dAware))) useD3D_ = (d3dAware != 0);
        attrs->Release();
    }
    logf("enc: async=%d d3dAware=%d", (int)async_, (int)useD3D_);

    // Feed NV12 surfaces straight from the GPU when the MFT is D3D aware.
    if (wantHardware && useD3D_) {
        UINT token = 0;
        if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &devMgr_)) && devMgr_ &&
            SUCCEEDED(devMgr_->ResetDevice(dev_, token))) {
            hr = transform_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)devMgr_);
            if (SUCCEEDED(hr)) d3dManagerReady_ = true;
            else logf("enc: SET_D3D_MANAGER hr=0x%08lx", (unsigned long)hr);
        } else {
            logf("enc: DXGI device manager init failed");
        }
    }

    if (!configureTypes()) { logf("enc: media type negotiation failed"); return false; }
    return true;
}

void MftEncoder::teardownProbe() {
    safeRelease(events_);
    safeRelease(codecApi_);
    safeRelease(transform_);
    safeRelease(devMgr_);
    async_ = useD3D_ = d3dManagerReady_ = false;
}

bool MftEncoder::open() {
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) { logf("enc: MFStartup hr=0x%08lx", (unsigned long)hr); return false; }

    // A registered hardware encoder can still be unusable (activation refused,
    // no compatible input type, driver mid-reset). Only the software encoder is
    // guaranteed, so a failed hardware probe is a downgrade, not a failure.
    bool ok = false;
    if (cfg_.allowHardware) ok = probe(true);
    if (!ok && cfg_.allowHardware) {
        logf("enc: hardware encoder unusable, falling back to software");
        teardownProbe();
    }
    if (!ok) ok = probe(false);
    if (!ok) { logf("enc: no usable %s encoder", cfg_.codec ? "HEVC" : "H.264"); return false; }

    applyCodecApi();

    if (FAILED(transform_->QueryInterface(g::iid_event_generator, (void**)&events_))) events_ = nullptr;

    transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    if (d3dManagerReady_)                     path_ = Path::GpuHardware;
    else if (hw_)                             path_ = Path::CpuHardware;
    else                                      path_ = Path::CpuSoftware;

    MFT_OUTPUT_STREAM_INFO si{};
    if (SUCCEEDED(transform_->GetOutputStreamInfo(outStream_, &si))) {
        outBufferSize_ = si.cbSize ? si.cbSize : (cfg_.w * cfg_.h * 3 / 2);
        mftAllocatesOutput_ = (si.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
    } else {
        outBufferSize_ = cfg_.w * cfg_.h * 3 / 2;
        mftAllocatesOutput_ = false;
    }

    if (!mftAllocatesOutput_) {
        if (FAILED(MFCreateSample(&outSample_))) return false;
        if (FAILED(MFCreateMemoryBuffer(outBufferSize_, &outBuffer_))) return false;
        outSample_->AddBuffer(outBuffer_);
    }

    if (path_ != Path::GpuHardware) {
        cpuNv12_.resize((size_t)cfg_.w * cfg_.h * 3 / 2);
        if (FAILED(MFCreateSample(&inSample_))) return false;
        if (FAILED(MFCreateMemoryBuffer((DWORD)cpuNv12_.size(), &inBuffer_))) return false;
        inSample_->AddBuffer(inBuffer_);
    }

    const char* name = path_ == Path::GpuHardware ? "hardware/GPU surfaces"
                     : path_ == Path::CpuHardware ? "hardware/system memory"
                                                  : "Microsoft software MFT";
    logf("enc: %s %ux%u @%ufps %u kbps, keyint %us, async=%d", name, cfg_.w, cfg_.h, cfg_.fps,
         cfg_.bitrate / 1000, cfg_.keyintSec, (int)async_);
    return true;
}

static void guidStr(const GUID& g, char* out, size_t n) {
    snprintf(out, n, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             (unsigned long)g.Data1, g.Data2, g.Data3,
             g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
             g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

bool MftEncoder::configureTypes() {
    // Encoders want the OUTPUT type first: input types are only enumerable once
    // the profile/format is known. Getting this backwards yields
    // MF_E_INVALIDMEDIATYPE from GetInputAvailableType and SetInputType alike.
    IMFMediaType* out = nullptr;
    if (FAILED(MFCreateMediaType(&out))) return false;
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, cfg_.codec ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    MFSetAttributeSize(out, MF_MT_FRAME_SIZE, cfg_.w, cfg_.h);
    MFSetAttributeRatio(out, MF_MT_FRAME_RATE, cfg_.fps, 1);
    MFSetAttributeRatio(out, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    out->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)(cfg_.bitrate * 0.7));
    out->SetUINT32(MF_MT_MPEG2_PROFILE, cfg_.codec ? 1 /*Main*/ : 100 /*High*/);

    HRESULT hr = transform_->SetOutputType(outStream_, out, 0);
    out->Release();
    if (FAILED(hr)) {
        logf("enc: SetOutputType(desired) hr=0x%08lx, trying MFT defaults", (unsigned long)hr);
        hr = E_FAIL;
        for (DWORD i = 0;; i++) {
            IMFMediaType* avail = nullptr;
            if (FAILED(transform_->GetOutputAvailableType(outStream_, i, &avail))) break;
            HRESULT h2 = transform_->SetOutputType(outStream_, avail, 0);
            avail->Release();
            if (SUCCEEDED(h2)) { hr = S_OK; break; }
        }
        if (FAILED(hr)) { logf("enc: no acceptable output type"); return false; }
    }

    // Prefer a type the MFT itself offers: it carries whatever private
    // attributes that encoder expects, and we only override geometry/rate.
    IMFMediaType* chosen = nullptr;
    for (DWORD i = 0;; i++) {
        IMFMediaType* avail = nullptr;
        HRESULT hgt = transform_->GetInputAvailableType(inStream_, i, &avail);
        if (FAILED(hgt)) {
            if (i == 0) logf("enc: GetInputAvailableType(0) hr=0x%08lx", (unsigned long)hgt);
            break;
        }
        GUID sub{};
        avail->GetGUID(MF_MT_SUBTYPE, &sub);
        char gs[64];
        guidStr(sub, gs, sizeof gs);
        logf("enc:   in[%lu] %s", (unsigned long)i, gs);
        if (!chosen) chosen = avail;
        else avail->Release();
    }

    hr = E_FAIL;
    if (chosen) {
        MFSetAttributeSize(chosen, MF_MT_FRAME_SIZE, cfg_.w, cfg_.h);
        MFSetAttributeRatio(chosen, MF_MT_FRAME_RATE, cfg_.fps, 1);
        hr = transform_->SetInputType(inStream_, chosen, 0);
        if (FAILED(hr)) logf("enc: SetInputType(from MFT type) hr=0x%08lx", (unsigned long)hr);
        chosen->Release();
    }

    if (FAILED(hr)) {
        IMFMediaType* in = nullptr;
        if (FAILED(MFCreateMediaType(&in))) return false;
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(in, MF_MT_FRAME_SIZE, cfg_.w, cfg_.h);
        MFSetAttributeRatio(in, MF_MT_FRAME_RATE, cfg_.fps, 1);
        MFSetAttributeRatio(in, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        hr = transform_->SetInputType(inStream_, in, 0);
        in->Release();
        if (FAILED(hr)) {
            logf("enc: SetInputType(NV12 %ux%u) hr=0x%08lx", cfg_.w, cfg_.h, (unsigned long)hr);
            return false;
        }
    }
    return true;
}

bool MftEncoder::applyCodecApi() {
    if (FAILED(transform_->QueryInterface(g::iid_codec_api, (void**)&codecApi_)) || !codecApi_) {
        logf("enc: no ICodecAPI (low-latency hints skipped)");
        return false;
    }

    auto setU32 = [&](const GUID& id, UINT32 v) {
        VARIANT var; VariantInit(&var); var.vt = VT_UI4; var.ulVal = v;
        return codecApi_->SetValue(&id, &var);
    };
    auto setBool = [&](const GUID& id, BOOL v) {
        VARIANT var; VariantInit(&var); var.vt = VT_BOOL; var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
        return codecApi_->SetValue(&id, &var);
    };

    setU32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    setU32(CODECAPI_AVEncCommonMeanBitRate, cfg_.bitrate * 7 / 10);
    setU32(CODECAPI_AVEncCommonBufferSize, cfg_.bitrate / (cfg_.fps ? cfg_.fps : 60) * 2);
    setU32(CODECAPI_AVEncMPVGOPSize, cfg_.keyintSec ? cfg_.keyintSec * cfg_.fps : 0xFFFFFFFFu);
    setU32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    setU32(CODECAPI_AVEncCommonQualityVsSpeed, 0);
    setBool(CODECAPI_AVEncCommonLowLatency, TRUE);
    setBool(CODECAPI_AVEncCommonRealTime, TRUE);
    return true;
}

void MftEncoder::close() {
    if (transform_) transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    if (transform_) transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    if (transform_) transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);

    safeRelease(outSample_);
    safeRelease(outBuffer_);
    safeRelease(inSample_);
    safeRelease(inBuffer_);
    safeRelease(codecApi_);
    safeRelease(events_);
    safeRelease(transform_);
    safeRelease(devMgr_);
    lastTex_ = nullptr;
    MFShutdown();
}

// -------------------------------------------------------------------- feed --

bool MftEncoder::submitGpu(ID3D11Texture2D* tex, int64_t ptsUs) {
    IMFMediaBuffer* buf = nullptr;
    HRESULT hr = MFCreateDXGISurfaceBuffer(g::iid_texture2d, tex, 0, FALSE, &buf);
    if (FAILED(hr)) {
        logf("enc: MFCreateDXGISurfaceBuffer hr=0x%08lx", (unsigned long)hr);
        return false;
    }
    IMFSample* sample = nullptr;
    hr = MFCreateSample(&sample);
    if (FAILED(hr)) { buf->Release(); return false; }
    sample->AddBuffer(buf);
    buf->Release();

    sample->SetSampleTime(ptsUs * 10);                       // 100 ns units
    sample->SetSampleDuration(10'000'000 / (cfg_.fps ? cfg_.fps : 60));

    hr = transform_->ProcessInput(inStream_, sample, 0);
    sample->Release();
    if (hr == MF_E_NOTACCEPTING) return false;
    if (FAILED(hr)) { logf("enc: ProcessInput(gpu) hr=0x%08lx", (unsigned long)hr); return false; }
    return true;
}

bool MftEncoder::submitCpu(const uint8_t* data, size_t size, int64_t ptsUs) {
    if (!inSample_ || !inBuffer_) return false;
    BYTE* dst = nullptr;
    DWORD maxLen = 0;
    HRESULT hr = inBuffer_->Lock(&dst, &maxLen, nullptr);
    if (FAILED(hr)) return false;
    size_t n = size < maxLen ? size : maxLen;
    memcpy(dst, data, n);
    inBuffer_->Unlock();
    inBuffer_->SetCurrentLength((DWORD)n);

    inSample_->SetSampleTime(ptsUs * 10);
    inSample_->SetSampleDuration(10'000'000 / (cfg_.fps ? cfg_.fps : 60));

    hr = transform_->ProcessInput(inStream_, inSample_, 0);
    if (hr == MF_E_NOTACCEPTING) return false;
    if (FAILED(hr)) { logf("enc: ProcessInput(cpu) hr=0x%08lx", (unsigned long)hr); return false; }
    return true;
}

bool MftEncoder::feedOne() {
    ID3D11Texture2D* bgra = nullptr;
    int64_t pts = 0;
    uint32_t w = cfg_.w, h = cfg_.h;

    if (capture_ && capture_(&bgra, &pts, &w, &h)) {
        if (w != cfg_.w || h != cfg_.h) {
            logf("enc: size change %ux%u -> %ux%u, rebuilding pipeline", cfg_.w, cfg_.h, w, h);
            sizeChanged_ = true;
            quit_.store(true);
            return false;
        }
        int next = slot_ ^ 1;
        if (ID3D11Texture2D* nv12 = conv_.convert(bgra, next)) {
            slot_ = next;
            lastTex_ = nv12;
            lastPts_ = pts;
        }
    }

    if (!lastTex_) return true;   // nothing captured yet

    bool ok;
    if (path_ == Path::GpuHardware) {
        ok = submitGpu(lastTex_, lastPts_);
    } else {
        if (!conv_.readback(slot_, cpuNv12_)) return true;
        ok = submitCpu(cpuNv12_.data(), cpuNv12_.size(), lastPts_);
    }
    if (!ok) {
        // MF_E_NOTACCEPTING means the encoder still holds a frame; the next
        // NeedInput event will pick this up again.
        return true;
    }
    frameIndex_++;
    if (wantKey_.exchange(false)) {
        VARIANT v; VariantInit(&v); v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
        codecApi_->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
    }
    return true;
}

// ------------------------------------------------------------------ output --

void MftEncoder::emit(const uint8_t* data, uint32_t size) {
    if (!data || size < 4) return;
    const bool hevc = cfg_.codec != 0;

    std::vector<NalRef> nals;
    splitNals(data, size, nals, hevc);

    bool key = false;
    std::vector<uint8_t> params;
    for (const NalRef& nal : nals) {
        if (isKeyNal(nal.type, hevc)) key = true;
        const bool isParam = hevc ? (nal.type == 32 || nal.type == 33 || nal.type == 34)
                                  : (nal.type == 7 || nal.type == 8);
        if (isParam) {
            appendStartCode(params);
            params.insert(params.end(), nal.p, nal.p + nal.size);
        }
    }

    if (!params.empty() && params != csd_) {
        csd_ = std::move(params);
        csdDirty_ = true;
    }

    // Config goes out before the first frame and again ahead of every IDR, so
    // a client that connects mid-stream still gets SPS/PPS and geometry.
    if ((csdDirty_ || key) && !csd_.empty() && onCsd_) {
        onCsd_(csd_.data(), (uint32_t)csd_.size(), cfg_.codec);
        csdDirty_ = false;
    }

    if (key) forceKeySeen_ = true;
    if (onOutput_) onOutput_(data, size);
}

void MftEncoder::drainOutput(bool /*flush*/) {
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob{};
        ob.dwStreamID = outStream_;

        IMFSample* provided = nullptr;
        if (!mftAllocatesOutput_) {
            provided = outSample_;
            outSample_->SetSampleTime(0);
            outSample_->SetSampleDuration(0);
            ob.pSample = outSample_;
        }

        DWORD status = 0;
        HRESULT hr = transform_->ProcessOutput(0, 1, &ob, &status);
        (void)provided;

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (!handleStreamChange()) { logf("enc: stream change renegotiation failed"); return; }
            continue;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return;
        if (hr == MF_E_TRANSFORM_ASYNC_MORE_DATA) return;
        if (FAILED(hr)) {
            // An async MFT reports E_UNEXPECTED when the output queue is simply
            // empty; that is the normal end of a drain, not a failure.
            if (!(async_ && hr == E_UNEXPECTED))
                logf("enc: ProcessOutput hr=0x%08lx", (unsigned long)hr);
            return;
        }

        IMFSample* sample = ob.pSample;
        if (sample) {
            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->GetBufferByIndex(0, &buf)) && buf) {
                BYTE* p = nullptr; DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&p, nullptr, &len)) && len > 0) {
                    emit(p, len);
                    buf->Unlock();
                }
                buf->Release();
            }
            // Only MFT-provided samples carry a reference we own; the sample we
            // handed in stays cached for the next ProcessOutput call.
            if (mftAllocatesOutput_) sample->Release();
            ob.pSample = nullptr;
        }
        (void)provided;
        if (ob.pEvents) ob.pEvents->Release();

        // An async MFT delivers one output per METransformHaveOutput event. A
        // further ProcessOutput call now blocks instead of returning empty, so
        // return and let the event queue wake us again.
        if (async_) return;
    }
}

bool MftEncoder::handleStreamChange() {
    for (DWORD i = 0;; i++) {
        IMFMediaType* mt = nullptr;
        if (FAILED(transform_->GetOutputAvailableType(outStream_, i, &mt))) break;
        HRESULT hr = transform_->SetOutputType(outStream_, mt, 0);
        mt->Release();
        if (SUCCEEDED(hr)) {
            MFT_OUTPUT_STREAM_INFO si{};
            if (SUCCEEDED(transform_->GetOutputStreamInfo(outStream_, &si)) && si.cbSize)
                outBufferSize_ = si.cbSize;
            mftAllocatesOutput_ = (si.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;

            // The new type may need a larger buffer than the cached sample has.
            safeRelease(outSample_);
            safeRelease(outBuffer_);
            if (!mftAllocatesOutput_) {
                if (FAILED(MFCreateSample(&outSample_))) return false;
                if (FAILED(MFCreateMemoryBuffer(outBufferSize_, &outBuffer_))) return false;
                outSample_->AddBuffer(outBuffer_);
            }
            logf("enc: output type renegotiated, buffer %lu bytes", (unsigned long)outBufferSize_);
            return true;
        }
    }
    return false;
}

// -------------------------------------------------------------------- loops --

void MftEncoder::loopAsync() {
    const int64_t period = 1'000'000 / (cfg_.fps ? cfg_.fps : 60);
    int64_t next = nowUs();
    logf("enc: async event loop up");

    while (!quit_.load()) {
        IMFMediaEvent* ev = nullptr;
        HRESULT hr = events_->GetEvent(50, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) continue;
        if (FAILED(hr)) { logf("enc: GetEvent hr=0x%08lx", (unsigned long)hr); break; }

        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        ev->Release();

        if (type == METransformNeedInput) {
            int64_t now = nowUs();
            if (now < next) {
                int64_t delta = next - now;
                if (delta > 0 && delta < 20000) Sleep((DWORD)((delta + 999) / 1000));
            }
            next += period;
            if (next < now) next = now + period;
            if (!feedOne()) break;
        } else if (type == METransformHaveOutput) {
            drainOutput(false);
        } else if (type == METransformDrainComplete) {
            break;
        }
    }
}

void MftEncoder::loopSync() {
    const int64_t period = 1'000'000 / (cfg_.fps ? cfg_.fps : 60);
    int64_t next = nowUs();
    logf("enc: sync tick loop up");

    while (!quit_.load()) {
        if (!feedOne()) break;
        drainOutput(false);
        next += period;
        int64_t now = nowUs();
        if (next > now) Sleep((DWORD)((next - now + 999) / 1000));
        else next = now;
    }
    // Flush remaining frames.
    transform_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    for (int i = 0; i < 200; i++) { drainOutput(true); Sleep(5); }
}

bool MftEncoder::run(CaptureCb capture, OutputCb onOutput, CsdCb onCsd) {
    capture_ = std::move(capture);
    onOutput_ = std::move(onOutput);
    onCsd_ = std::move(onCsd);
    quit_.store(false);

    if (!open()) { close(); return false; }

    if (async_ && events_) loopAsync();
    else loopSync();

    close();
    return quit_.load() && !sizeChanged_;
}

} // namespace pc
