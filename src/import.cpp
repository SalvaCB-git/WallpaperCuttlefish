// Import: what the player gets is always cheap to play, whatever the original was.
#define INITGUID
#include "import.h"
#include <algorithm>
#include <initializer_list>
#include <codecapi.h>
#include <d3d11_4.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <stdlib.h>
#include <strmif.h>
#include <wincodec.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
using std::max;
using std::min;

#define TRY(x) do { const HRESULT hr_ = (x); if (FAILED(hr_)) return hr_; } while (0)
constexpr DWORD kVideo = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
// MF_XVP_DISABLE_FRC, missing in MinGW {2C0AFA19-7A97-4D5A-9EE8-16D4FC518D8C}
constexpr GUID kKeepRate = {0x2c0afa19, 0x7a97, 0x4d5a, {0x9e, 0xe8, 0x16, 0xd4, 0xfc, 0x51, 0x8d, 0x8c}};
constexpr LONGLONG kSecond = 10000000;    // Media Foundation counts in 100 ns

// Enough to fill the monitor, never enlarged: the card does that for free while it plays. Encoders want even sizes.
static void OutputSize(UINT& w, UINT& h, SIZE monitor) {
    double scale = max(double(monitor.cx) / w, double(monitor.cy) / h);
    scale = min(min(scale, 1.0), min(4096.0 / w, 2304.0 / h));                   // the largest picture of H.264 in most cards
    w = max(2u, UINT(w * scale + 0.5) & ~1u);
    h = max(2u, UINT(h * scale + 0.5) & ~1u);
}
static void Describe(IMFMediaType* t, const GUID& format, UINT w, UINT h, UINT rate, UINT per) {
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, format);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (rate) MFSetAttributeRatio(t, MF_MT_FRAME_RATE, rate, per);
    if (format == MFVideoFormat_RGB32) { t->SetUINT32(MF_MT_DEFAULT_STRIDE, w * 4); return; }    // top to bottom
    t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);                 // the only colours the player knows
    t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
}

// ---------------------------------------------------------------- Writer: frames at a constant rate
struct Writer {
    ComPtr<IMFSinkWriter> sink;
    DWORD stream;
    UINT rate, per;                       // frames per second as a fraction
    LONGLONG frames;

    LONGLONG Due() const { return frames * kSecond * per / rate; }
    HRESULT Open(const wchar_t* to, IUnknown* device, const GUID& input, UINT w, UINT h) {
        ComPtr<IMFAttributes> a, encoder;
        ComPtr<IMFMediaType> out, in;
        TRY(MFCreateAttributes(&a, 3));
        a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        if (device) a->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, device);
        TRY(MFCreateSinkWriterFromURL(to, nullptr, a.Get(), &sink));
        TRY(MFCreateMediaType(&out));
        Describe(out.Get(), MFVideoFormat_H264, w, h, rate, per);
        const double fps = double(rate) / per, bits = 0.1 * w * h * (fps * 0.75 + 15);      // 22 Mb/s for 2560x1440 at 60
        out->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT>(max(bits, 2e6)));
        out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        TRY(sink->AddStream(out.Get(), &stream));
        TRY(MFCreateMediaType(&in));
        Describe(in.Get(), input, w, h, rate, per);
        TRY(MFCreateAttributes(&encoder, 4));
        encoder->SetUINT32(CODECAPI_AVEncMPVGOPSize, static_cast<UINT>(fps + 0.5));         // going on from a pause starts at a key frame: one a second
        encoder->SetUINT32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        // That rate is an average for ordinary videos. Very busy ones, like a sky full of moving stars, get as much as they need.
        encoder->SetUINT32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_UnconstrainedVBR);
        encoder->SetUINT32(CODECAPI_AVEncVideoMaxQP, 20);
        TRY(sink->SetInputMediaType(stream, in.Get(), encoder.Get()));
        return sink->BeginWriting();
    }
    // Shows it until that time: as it comes the first time, copies after that, and not at all if the time is already past.
    // It may be in a texture of the decoder, of which there are few: nothing may hold on to it for long.
    HRESULT Until(IMFSample* picture, LONGLONG end) {
        ComPtr<IMFMediaBuffer> copy;
        ComPtr<IMFSample> s = picture;
        DWORD size;
        end -= kSecond * per / rate / 2;  // the nearest frame: times are rounded
        if (Due() >= end) return S_OK;
        if (Due() + kSecond * per / rate < end) {            // it will be repeated: copy it while it is still ours
            TRY(picture->GetTotalLength(&size));
            TRY(MFCreateMemoryBuffer(size, &copy));
            TRY(picture->CopyToBuffer(copy.Get()));
        }
        for (;;) {
            const LONGLONG at = Due();
            frames++;
            s->SetSampleTime(at);
            s->SetSampleDuration(Due() - at);
            TRY(sink->WriteSample(stream, s.Get()));
            if (Due() >= end) return S_OK;
            TRY(MFCreateSample(&s));
            TRY(s->AddBuffer(copy.Get()));
        }
    }
};

// ---------------------------------------------------------------- Video
// The file says its rate, but when frames have different lengths (phones, screen recordings) that is only an average: look at
// the first ones, still compressed, and take a usual rate that is fast enough for them.
static HRESULT ChooseRate(const wchar_t* file, IMFMediaType* native, UINT& rate, UINT& per) {
    ComPtr<IMFSourceReader> reader;       // of its own: one that converts cannot be used like this
    TRY(MFCreateSourceReaderFromURL(file, nullptr, &reader));
    TRY(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE));
    TRY(reader->SetStreamSelection(kVideo, TRUE));
    LONGLONG at[240];
    int n = 0;
    while (n < 240) {
        DWORD flags;
        ComPtr<IMFSample> sample;
        TRY(reader->ReadSample(kVideo, 0, nullptr, &flags, &at[n], &sample));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (sample) n++;
    }
    std::sort(at, at + n);                // they come in decoding order
    for (int i = 0; i + 1 < n; i++) at[i] = at[i + 1] - at[i];
    if (n > 1) std::sort(at, at + n - 1);
    const bool known = SUCCEEDED(MFGetAttributeRatio(native, MF_MT_FRAME_RATE, &rate, &per)) && rate && per;
    const bool regular = known && (n < 2 || (at[n - 2] - at[0] < kSecond / 400 && abs(at[0] - kSecond * per / rate) < kSecond / 400));
    if (regular && rate >= per && rate <= 60.5 * per) return S_OK;
    const double usual = n < 2 || at[(n - 1) / 2] <= 0 ? 30 : double(kSecond) / at[(n - 1) / 2] - 1.5;
    per = 1; rate = 60;
    for (const UINT r : {50u, 30u, 25u, 24u}) if (r >= usual) rate = r;
    return S_OK;
}
static HRESULT ImportVideo(const wchar_t* from, const wchar_t* to, SIZE monitor, bool (*progress)(int)) {
    ComPtr<ID3D11Device> device;
    ComPtr<IMFDXGIDeviceManager> manager;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                    D3D11_SDK_VERSION, &device, nullptr, nullptr))) {
        ComPtr<ID3D11Multithread> lock;
        UINT token;
        TRY(device.As(&lock));
        lock->SetMultithreadProtected(TRUE);
        TRY(MFCreateDXGIDeviceManager(&token, &manager));
        TRY(manager->ResetDevice(device.Get(), token));
    }
    ComPtr<IMFAttributes> a;
    ComPtr<IMFSourceReader> reader;
    TRY(MFCreateAttributes(&a, 3));
    if (manager) a->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.Get());
    a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    a->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);       // size, colour and interlacing
    TRY(MFCreateSourceReaderFromURL(from, a.Get(), &reader));
    TRY(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE));
    TRY(reader->SetStreamSelection(kVideo, TRUE));

    ComPtr<IMFMediaType> native, output;
    UINT w, h, px = 1, py = 1;
    Writer out = {};
    TRY(reader->GetNativeMediaType(kVideo, 0, &native));
    TRY(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &w, &h));
    if (FAILED(MFGetAttributeRatio(native.Get(), MF_MT_PIXEL_ASPECT_RATIO, &px, &py)) || !px || !py) px = py = 1;
    TRY(ChooseRate(from, native.Get(), out.rate, out.per));
    if (!w || !h) return MF_E_INVALIDMEDIATYPE;
    w = MulDiv(w, px, py);
    OutputSize(w, h, monitor);
    TRY(MFCreateMediaType(&output));
    Describe(output.Get(), MFVideoFormat_NV12, w, h, 0, 0);
    TRY(reader->SetCurrentMediaType(kVideo, nullptr, output.Get()));
    // Windows' video processor also changes the rate to the one in the file, losing pictures of irregular videos. Not wanted.
    ComPtr<IMFSourceReaderEx> chain;
    ComPtr<IMFTransform> step;
    TRY(reader.As(&chain));
    for (DWORD i = 0; SUCCEEDED(chain->GetTransformForStream(kVideo, i, nullptr, step.ReleaseAndGetAddressOf())); i++) {
        ComPtr<IMFAttributes> options;
        if (SUCCEEDED(step->GetAttributes(&options))) options->SetUINT32(kKeepRate, TRUE);
    }
    TRY(out.Open(to, manager.Get(), MFVideoFormat_NV12, w, h));

    PROPVARIANT v = {};
    reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v);
    const LONGLONG length = v.vt == VT_UI8 && v.uhVal.QuadPart ? v.uhVal.QuadPart : kSecond;
    ComPtr<IMFSample> previous;           // a frame stays until the next one comes
    LONGLONG first = -1, at = 0, lasts = 0;
    for (;;) {
        DWORD flags;
        LONGLONG time;
        ComPtr<IMFSample> sample;
        TRY(reader->ReadSample(kVideo, 0, nullptr, &flags, &time, &sample));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        if (first < 0) first = time;
        at = time - first;
        if (previous) TRY(out.Until(previous.Get(), at));
        if (FAILED(sample->GetSampleDuration(&lasts)) || lasts <= 0) lasts = kSecond * out.per / out.rate;
        previous = sample;
        if (!progress(static_cast<int>(min(99LL, at * 100 / length)))) return E_ABORT;
    }
    if (!previous) return MF_E_INVALID_FILE_FORMAT;
    TRY(out.Until(previous.Get(), at + max(lasts, kSecond * out.per / out.rate)));
    return out.sink->Finalize();
}

// ---------------------------------------------------------------- GIF
static UINT Metadata(IWICMetadataQueryReader* q, const wchar_t* name, UINT missing) {
    PROPVARIANT v = {};
    if (!q || FAILED(q->GetMetadataByName(name, &v))) return missing;
    return v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI1 ? v.bVal : missing;
}
static HRESULT ImportGif(const wchar_t* from, const wchar_t* to, bool (*progress)(int)) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> gif;
    ComPtr<IWICMetadataQueryReader> info;
    UINT count;
    TRY(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
    TRY(wic->CreateDecoderFromFilename(from, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &gif));
    TRY(gif->GetFrameCount(&count));
    TRY(gif->GetMetadataQueryReader(&info));
    const UINT w = Metadata(info.Get(), L"/logscrdesc/Width", 0), h = Metadata(info.Get(), L"/logscrdesc/Height", 0);
    if (!w || !h || !count || w > 4096 || h > 2304) return MF_E_INVALID_FILE_FORMAT;

    // Times go in hundredths of a second: the rate is the slowest one that gives every picture its exact time.
    const auto delay = [&](UINT i) -> UINT {
        ComPtr<IWICBitmapFrameDecode> f;
        ComPtr<IWICMetadataQueryReader> q;
        if (SUCCEEDED(gif->GetFrame(i, &f))) f->GetMetadataQueryReader(&q);
        const UINT d = Metadata(q.Get(), L"/grctlext/Delay", 10);
        return d < 2 ? 10 : d;            // like web browsers: 0 and 1 mean "not said"
    };
    UINT step = 0, total = 0;
    for (UINT i = 0; i < count; i++) {
        const UINT d = delay(i);
        total += d;
        for (UINT b = d; b;) { const UINT r = step % b; step = b; b = r; }       // greatest common divisor
    }
    step = max(2u, min(step, 10u));       // 10 to 50 frames per second
    UINT zoom = 1;                        // small ones grow in whole steps: their pixels stay sharp and the encoder has enough to work with
    while (min(w, h) * zoom < 360 && max(w, h) * (zoom + 1) <= 2048) zoom++;
    const UINT ow = w * zoom & ~1u, oh = h * zoom & ~1u;
    Writer out = {};
    out.rate = 100; out.per = step;
    TRY(out.Open(to, nullptr, MFVideoFormat_RGB32, ow, oh));

    const size_t size = static_cast<size_t>(w) * h;
    auto* canvas = static_cast<DWORD*>(calloc(size * 3, 4));                     // the picture, a copy to go back to, and the new part
    if (!canvas) return E_OUTOFMEMORY;
    struct Free { void* p; ~Free() { free(p); } } const guard = {canvas};
    DWORD *saved = canvas + size, *part = saved + size;
    LONGLONG end = 0;
    const UINT turns = total >= 400 ? 1 : (400 + total - 1) / total;             // at least 4 s: going back to the start costs more than going on
    for (UINT k = 0; k < count * turns; k++) {
        const UINT i = k % count;
        if (!i) memset(canvas, 0, size * 4);
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICMetadataQueryReader> q;
        ComPtr<IWICFormatConverter> bgra;
        UINT fw, fh;
        TRY(gif->GetFrame(i, &frame));
        frame->GetMetadataQueryReader(&q);
        TRY(wic->CreateFormatConverter(&bgra));
        TRY(bgra->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
        TRY(bgra->GetSize(&fw, &fh));
        const UINT left = Metadata(q.Get(), L"/imgdesc/Left", 0), top = Metadata(q.Get(), L"/imgdesc/Top", 0);
        const UINT disposal = Metadata(q.Get(), L"/grctlext/Disposal", 0);
        if (left >= w || top >= h) continue;
        fw = min(fw, w - left); fh = min(fh, h - top);
        const WICRect all = {0, 0, static_cast<INT>(fw), static_cast<INT>(fh)};
        TRY(bgra->CopyPixels(&all, fw * 4, fw * fh * 4, reinterpret_cast<BYTE*>(part)));
        if (disposal == 3) memcpy(saved, canvas, size * 4);
        for (UINT y = 0; y < fh; y++) for (UINT x = 0; x < fw; x++)
            if (part[y * fw + x] >> 24 > 127) canvas[(top + y) * w + left + x] = part[y * fw + x];

        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFSample> picture;
        BYTE* bits;
        TRY(MFCreateMemoryBuffer(ow * oh * 4, &buffer));
        TRY(buffer->Lock(&bits, nullptr, nullptr));
        for (UINT y = 0; y < oh; y++) for (UINT x = 0; x < ow; x++) reinterpret_cast<DWORD*>(bits)[y * ow + x] = canvas[y / zoom * w + x / zoom];
        buffer->Unlock();
        buffer->SetCurrentLength(ow * oh * 4);
        TRY(MFCreateSample(&picture));
        TRY(picture->AddBuffer(buffer.Get()));
        end += delay(i) * (kSecond / 100);
        TRY(out.Until(picture.Get(), end));

        if (disposal == 3) memcpy(canvas, saved, size * 4);
        else if (disposal == 2) for (UINT y = 0; y < fh; y++) memset(canvas + (top + y) * w + left, 0, fw * 4);
        if (!progress(static_cast<int>(k * 100 / (count * turns)))) return E_ABORT;
    }
    return out.frames ? out.sink->Finalize() : MF_E_INVALID_FILE_FORMAT;
}

HRESULT Import(const wchar_t* from, const wchar_t* to, SIZE monitor, bool (*progress)(int percent)) {
    TRY(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    const int n = lstrlenW(from);
    const bool gif = n > 4 && !lstrcmpiW(from + n - 4, L".gif");
    const HRESULT hr = gif ? ImportGif(from, to, progress) : ImportVideo(from, to, monitor, progress);
    MFShutdown();
    if (FAILED(hr)) DeleteFileW(to);      // the writer is closed by now
    return hr;
}
