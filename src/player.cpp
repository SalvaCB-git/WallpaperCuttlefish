// WallpaperCuttlefish player: one process for every monitor, one thread for each video. It exists only while there is
// something to see; the resident starts it and gives the commands.
//   WallpaperCuttlefish.Player.exe <resident window> <log 0|1> [<still window> <position in ms> <fit> <video>]...
#define INITGUID
#include "common.h"
#include <d3d11_4.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdlib.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

constexpr DWORD kVideo = MF_SOURCE_READER_FIRST_VIDEO_STREAM;

static HWND   g_resident;
static HANDLE g_deviceReady;
static ComPtr<ID3D11Device> g_device;
static ComPtr<IMFDXGIDeviceManager> g_manager;

static double Now() {                     // milliseconds
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}
// The driver was updated, or the card reset: nothing here works any more. The resident will start another player.
static void ExitIfDeviceLost() {
    if (g_device && FAILED(g_device->GetDeviceRemovedReason())) { Log("device lost"); TerminateProcess(GetCurrentProcess(), 2); }
}
#define TRY(x) do { const HRESULT hr_ = (x); if (FAILED(hr_)) { Log("%s: %08lx", #x, hr_); return hr_; } } while (0)

// ---------------------------------------------------------------- One monitor
struct Screen {
    int index;                            // for the log
    HWND still, wnd;                      // the resident's picture and, on top of it, the video
    const wchar_t* file;
    bool whole;                           // all of it with black bands, instead of cutting what does not fit
    LONGLONG pos;                         // in 100 ns, like Media Foundation
    HANDLE thread, wake;                  // wake: there is a new command
    volatile LONG cmd;

    HRESULT Open();
    HRESULT Read();
    HRESULT Draw(ID3D11Texture2D** target);
    HRESULT Play();
    HRESULT PaintStill();

    UINT width, height;                   // of the monitor
    UINT32 videoWidth, videoHeight;
    LONGLONG time, lasts;                 // of the current frame
    bool looped;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFSample> sample;             // current frame
    ComPtr<IDCompositionDevice> dcomp;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<ID3D11VideoDevice> videoDevice;
    ComPtr<ID3D11VideoContext1> videoContext;
    ComPtr<ID3D11VideoProcessorEnumerator> sizes;
    ComPtr<ID3D11VideoProcessor> processor;
};
static Screen g_screens[kMaxMonitors];
static int    g_count;

HRESULT Screen::Open() {
    // Opening the file does not need the device, which takes most of the time to start.
    ComPtr<IMFSourceResolver> resolver;
    ComPtr<IUnknown> object;
    ComPtr<IMFMediaSource> source;
    MF_OBJECT_TYPE type;
    TRY(MFCreateSourceResolver(&resolver));
    TRY(resolver->CreateObjectFromURL(file, MF_RESOLUTION_MEDIASOURCE, nullptr, &type, &object));
    TRY(object.As(&source));
    WaitForSingleObject(g_deviceReady, INFINITE);
    g_device->GetImmediateContext(&context);

    ComPtr<IMFAttributes> attributes;
    TRY(MFCreateAttributes(&attributes, 3));
    attributes->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, g_manager.Get());
    attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
    TRY(MFCreateSourceReaderFromMediaSource(source.Get(), attributes.Get(), &reader));
    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);              // the sound is not even opened
    TRY(reader->SetStreamSelection(kVideo, TRUE));
    ComPtr<IMFMediaType> native, output;
    TRY(reader->GetNativeMediaType(kVideo, 0, &native));
    TRY(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &videoWidth, &videoHeight));
    TRY(MFCreateMediaType(&output));
    output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    TRY(reader->SetCurrentMediaType(kVideo, nullptr, output.Get()));

    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    TRY(g_device.As(&dxgi));
    TRY(dxgi->GetAdapter(&adapter));
    TRY(adapter->GetParent(IID_PPV_ARGS(&factory)));
    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Width = width; d.Height = height; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1; d.BufferCount = 2; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL; d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    TRY(factory->CreateSwapChainForComposition(g_device.Get(), &d, nullptr, &swap));
    ComPtr<IDCompositionVisual> visual;
    TRY(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&dcomp)));
    TRY(dcomp->CreateTargetForHwnd(wnd, FALSE, &target));
    TRY(dcomp->CreateVisual(&visual));
    TRY(visual->SetContent(swap.Get()));
    TRY(target->SetRoot(visual.Get()));

    // The video processor of the card crops, scales and converts the colour in one go.
    TRY(g_device.As(&videoDevice));
    TRY(context.As(&videoContext));
    const D3D11_VIDEO_PROCESSOR_CONTENT_DESC c = {D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, videoWidth, videoHeight, {60, 1},
                                                  width, height, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
    TRY(videoDevice->CreateVideoProcessorEnumerator(&c, &sizes));
    TRY(videoDevice->CreateVideoProcessor(sizes.Get(), 0, &processor));
    // The largest part of one rectangle with the shape of the other: of the video to fill the monitor, or of the monitor to see it all.
    const auto shaped = [](LONG w, LONG h, LONG byW, LONG byH) {
        RECT r = {0, 0, w, h};
        const LONG fw = MulDiv(h, byW, byH), fh = MulDiv(w, byH, byW);
        if (fw < w) { r.left = (w - fw) / 2; r.right = r.left + fw; }
        else if (fh < h) { r.top = (h - fh) / 2; r.bottom = r.top + fh; }
        return r;
    };
    const RECT part = whole ? shaped(width, height, videoWidth, videoHeight) : shaped(videoWidth, videoHeight, width, height);
    if (whole) videoContext->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &part);
    else videoContext->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &part);
    videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);      // no noise filters or the like
    videoContext->VideoProcessorSetStreamColorSpace1(processor.Get(), 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    videoContext->VideoProcessorSetOutputColorSpace1(processor.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);

    if (pos) {
        PROPVARIANT at = {};
        at.vt = VT_I8; at.hVal.QuadPart = pos;
        if (FAILED(reader->SetCurrentPosition(GUID{}, at))) pos = 0;             // the file is now another one, and shorter
    }
    do TRY(Read()); while (time + 50000 < pos && !looped);   // the reader goes back to a key frame: up to the exact one
    looped = false;
    return S_OK;
}

HRESULT Screen::Read() {                  // the next frame; after the last one, the first
    for (int ends = 0;;) {
        DWORD flags;
        sample.Reset();
        TRY(reader->ReadSample(kVideo, 0, nullptr, &flags, &time, &sample));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (++ends > 1) return MF_E_INVALID_FILE_FORMAT; // not a single frame between two ends
            const PROPVARIANT start = [] { PROPVARIANT v = {}; v.vt = VT_I8; return v; }();
            TRY(reader->SetCurrentPosition(GUID{}, start));
            looped = true;
        } else if (sample) {
            if (FAILED(sample->GetSampleDuration(&lasts))) lasts = 333333;
            return S_OK;
        }
    }
}

HRESULT Screen::Draw(ID3D11Texture2D** out) {                // the current frame on the buffer that is not on screen
    ComPtr<IMFMediaBuffer> media;
    ComPtr<IMFDXGIBuffer> dxgi;
    ComPtr<ID3D11Texture2D> frame, back;
    UINT slice;
    TRY(sample->GetBufferByIndex(0, &media));
    TRY(media.As(&dxgi));                 // fails if the card cannot decode it: this program never does it with the CPU
    TRY(dxgi->GetResource(IID_PPV_ARGS(&frame)));
    TRY(dxgi->GetSubresourceIndex(&slice));
    TRY(swap->GetBuffer(0, IID_PPV_ARGS(&back)));
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC in = {};
    in.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D; in.Texture2D.ArraySlice = slice;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC to = {};
    to.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> input;
    ComPtr<ID3D11VideoProcessorOutputView> output;
    TRY(videoDevice->CreateVideoProcessorInputView(frame.Get(), sizes.Get(), &in, &input));
    TRY(videoDevice->CreateVideoProcessorOutputView(back.Get(), sizes.Get(), &to, &output));
    D3D11_VIDEO_PROCESSOR_STREAM stream = {};
    stream.Enable = TRUE; stream.pInputSurface = input.Get();
    TRY(videoContext->VideoProcessorBlt(processor.Get(), output.Get(), 0, 1, &stream));
    if (out) *out = back.Detach();
    return S_OK;
}

HRESULT Screen::PaintStill() {            // the only time that a frame goes through the CPU
    ComPtr<ID3D11Texture2D> frame, copy;
    TRY(Draw(&frame));
    D3D11_TEXTURE2D_DESC d;
    frame->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    TRY(g_device->CreateTexture2D(&d, nullptr, &copy));
    context->CopyResource(copy.Get(), frame.Get());
    D3D11_MAPPED_SUBRESOURCE map;
    TRY(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &map));
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = map.RowPitch / 4; bi.bmiHeader.biHeight = -static_cast<LONG>(height);
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    const HDC dc = GetDC(still);          // a window of the resident: Windows keeps what is drawn there
    const int lines = SetDIBitsToDevice(dc, 0, 0, width, height, 0, 0, 0, height, map.pData, &bi, DIB_RGB_COLORS);
    GdiFlush();
    ReleaseDC(still, dc);
    context->Unmap(copy.Get(), 0);
    return lines ? S_OK : E_FAIL;
}

HRESULT Screen::Play() {
    TRY(Open());
    TRY(Draw(nullptr));
    TRY(swap->Present(0, 0));
    TRY(dcomp->Commit());
    PostMessageW(g_resident, WM_PLAYER_FIRST, reinterpret_cast<WPARAM>(still), 0);
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    double start = Now() - time / 1e4;    // when the frame 0 was due
    LONGLONG shown = time;
    unsigned frames = 1, late = 0;
    HRESULT hr = S_OK;
    while (cmd != CMD_STOP) {
        if (cmd == CMD_HOLD) {
            while (cmd == CMD_HOLD) WaitForSingleObject(wake, INFINITE);
            start = Now() - shown / 1e4;
            continue;
        }
        const double before = Now();
        const LONGLONG previous = time, stays = lasts;
        if (FAILED(hr = Read())) break;
        if (looped) { looped = false; start = before + (stays - time) / 1e4; }               // the last frame has its turn too
        else if (time < previous) { hr = MF_E_INVALID_TIMESTAMP; break; }
        const double wait = start + time / 1e4 - Now();
        if (wait > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(wait * 1e4);
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, INFINITE);
        } else if (++late && wait < -200) start = Now() - time / 1e4;                        // asleep, or a slow disk: go on from here
        const double due = Now();
        if (FAILED(hr = Draw(nullptr)) || FAILED(hr = swap->Present(0, 0))) break;
        // shortcut: seen once after Explorer was killed twice in a row, cause unknown. Look here if a video crawls.
        if (Now() - due > 300) Log("monitor %d: stalled %.0f ms while drawing", index, Now() - due);
        shown = time; frames++;
    }
    CloseHandle(timer);
    if (FAILED(hr)) return hr;
    Log("monitor %d: %u frames, %u late", index, frames, late);
    pos = shown;
    if (FAILED(PaintStill())) return S_OK;                   // there is no picture to show, but nothing wrong with the video
    DWORD_PTR ignored;
    SendMessageTimeoutW(g_resident, WM_PLAYER_STOPPED, reinterpret_cast<WPARAM>(still), static_cast<LPARAM>(shown / 10000), SMTO_ABORTIFHUNG, 1000, &ignored);
    Sleep(100);                           // the picture has to be on screen before the video goes away; DwmFlush only waits for one monitor
    return S_OK;
}

static DWORD WINAPI PlayThread(void* p) {
    Screen& s = *static_cast<Screen*>(p);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const HRESULT hr = s.Play();
    if (FAILED(hr)) {
        ExitIfDeviceLost();
        s.cmd = CMD_STOP;
        PostMessageW(g_resident, WM_PLAYER_FAILED, reinterpret_cast<WPARAM>(s.still), hr);
    }
    // Everything this video was using. The device stays while there are others.
    s.processor.Reset(); s.sizes.Reset(); s.videoContext.Reset(); s.videoDevice.Reset();
    s.target.Reset(); s.swap.Reset(); s.dcomp.Reset();
    s.sample.Reset(); s.reader.Reset();
    if (s.context) s.context->Flush();
    s.context.Reset();
    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------- Process
static DWORD WINAPI CreateDevice(void*) { // in parallel with the rest: it takes 160 ms with an NVIDIA driver
    // Without the driver's own threads, it uses a third of the CPU.
    const UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT
                     | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
    ComPtr<ID3D11Multithread> lock;
    UINT token;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &g_device, nullptr, nullptr);
    if (SUCCEEDED(hr)) hr = g_device.As(&lock);
    if (SUCCEEDED(hr)) { lock->SetMultithreadProtected(TRUE); hr = MFCreateDXGIDeviceManager(&token, &g_manager); }
    if (SUCCEEDED(hr)) hr = g_manager->ResetDevice(g_device.Get(), token);
    if (FAILED(hr)) { Log("no device: %08lx", hr); TerminateProcess(GetCurrentProcess(), 2); }
    SetEvent(g_deviceReady);
    return 0;
}
static void StartThread(Screen& s) {
    ShowWindow(s.wnd, SW_SHOWNOACTIVATE);
    s.thread = CreateThread(nullptr, 0, PlayThread, &s, 0, nullptr);
}
static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PLAYER_CMD && wp < static_cast<WPARAM>(g_count)) {
        Screen& s = g_screens[wp];
        InterlockedExchange(&s.cmd, static_cast<LONG>(lp));
        SetEvent(s.wake);
        if (lp == CMD_RUN && !s.thread) StartThread(s);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 1;
    const auto handle = [](const wchar_t* s) { return reinterpret_cast<HWND>(static_cast<ULONG_PTR>(wcstoul(s, nullptr, 10))); };
    g_resident = handle(argv[1]);
    if (argv[2][0] == L'1') g_log = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD pid = 0;
    GetWindowThreadProcessId(g_resident, &pid);
    const HANDLE resident = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!resident || FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) return 1;
    g_deviceReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, CreateDevice, nullptr, 0, nullptr));

    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW; wc.lpszClassName = APP L".Video";
    RegisterClassW(&wc);
    wc.lpfnWndProc = WndProc; wc.lpszClassName = APP L".Player";
    RegisterClassW(&wc);
    for (int i = 3; i + 3 < argc && g_count < kMaxMonitors; i += 4) {
        Screen& s = g_screens[g_count];
        s.index = g_count++;
        s.still = handle(argv[i]);
        s.pos = wcstoul(argv[i + 1], nullptr, 10) * 10000LL;
        s.whole = argv[i + 2][0] == L'0' + FIT_WHOLE;
        s.file = argv[i + 3];
        s.cmd = CMD_STOP;
        s.wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        // Same place and size as the still window, and just above it. This thread has to keep taking messages: Explorer
        // shares its input queue with it.
        const HWND parent = GetAncestor(s.still, GA_PARENT);
        RECT r;
        GetWindowRect(s.still, &r);
        MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&r), 2);
        s.width = r.right - r.left; s.height = r.bottom - r.top;
        s.wnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY, APP L".Video", L"",
                                WS_CHILD, r.left, r.top, s.width, s.height, parent, nullptr, nullptr, nullptr);
        const HWND above = GetWindow(s.still, GW_HWNDPREV);
        SetWindowPos(s.wnd, above ? above : HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    const HWND commands = CreateWindowExW(0, APP L".Player", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    PostMessageW(g_resident, WM_PLAYER_READY, reinterpret_cast<WPARAM>(commands), 0);

    for (;;) {
        HANDLE waits[kMaxMonitors + 1] = {resident};
        Screen* who[kMaxMonitors + 1];
        DWORD n = 1;
        for (int i = 0; i < g_count; i++) if (g_screens[i].thread) { who[n] = &g_screens[i]; waits[n++] = g_screens[i].thread; }
        const DWORD r = MsgWaitForMultipleObjects(n, waits, FALSE, INFINITE, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        if (r == WAIT_OBJECT_0) break;    // the resident died: without it, nobody would stop this
        if (r >= WAIT_OBJECT_0 + n) continue;
        Screen& s = *who[r - WAIT_OBJECT_0];
        CloseHandle(s.thread);
        s.thread = nullptr;
        if (s.cmd != CMD_STOP) { StartThread(s); continue; } // it was wanted again while it was finishing
        ShowWindow(s.wnd, SW_HIDE);
        if (n == 2) break;                // it was the last one
    }
    Log("player ends");
    TerminateProcess(GetCurrentProcess(), 0);                // quicker than unloading the graphics driver
    return 0;
}
