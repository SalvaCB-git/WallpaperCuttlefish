// Tests the importer. No window, no desktop:
//   g++ -std=c++17 -Os -static -municode -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000008 test/import.cpp ^
//       src/import.cpp -o bin/import.exe -ld3d11 -lmfplat -lmfreadwrite -lmfuuid -lwindowscodecs -lstrmiids -lole32 -loleaut32 -luuid
//   bin\import.exe                        makes its own files
//   bin\import.exe from to width height   imports one
#include "../src/import.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <initializer_list>
#include <math.h>
#include <wincodec.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

static int g_failed;
static void Check(bool ok, const char* what) { g_failed += !ok; printf("  %-6s %s\n", ok ? "ok" : "FAILED", what); }
static bool Go(int) { return true; }
static bool Stop(int percent) { return percent < 20; }

struct Facts { HRESULT hr; UINT w, h; int frames, keys; double seconds, longest, shortest; BYTE luma[600]; };
static Facts Look(const wchar_t* file) {
    Facts f = {}; f.shortest = 1e9;
    ComPtr<IMFSourceReader> r; ComPtr<IMFMediaType> t, o; ComPtr<IMFAttributes> a;
    MFCreateAttributes(&a, 1);
    if (FAILED(f.hr = MFCreateSourceReaderFromURL(file, a.Get(), &r))) return f;
    r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &t);
    GUID sub; t->GetGUID(MF_MT_SUBTYPE, &sub); if (sub != MFVideoFormat_H264) f.hr = E_FAIL;
    MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &f.w, &f.h);
    DWORD flags; LONGLONG at, previous = -1;
    for (;;) {                            // still compressed: which ones are key frames
        ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &at, &s)) || flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        UINT32 key = 0; if (s) s->GetUINT32(MFSampleExtension_CleanPoint, &key); f.keys += key;
    }
    MFCreateMediaType(&o); o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); o->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (FAILED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, o.Get()))) { f.hr = E_FAIL; return f; }
    PROPVARIANT zero = {}; zero.vt = VT_I8; r->SetCurrentPosition(GUID{}, zero);
    for (;;) {
        ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &at, &s)) || flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!s) continue;
        ComPtr<IMFMediaBuffer> b; BYTE* p; DWORD n; s->ConvertToContiguousBuffer(&b); b->Lock(&p, nullptr, &n);
        if (f.frames < 600) f.luma[f.frames] = p[f.w * (f.h / 2) + f.w / 2];
        b->Unlock();
        if (previous >= 0) { const double d = (at - previous) / 1e7; if (d > f.longest) f.longest = d; if (d < f.shortest) f.shortest = d; }
        previous = at; f.frames++;
        LONGLONG d = 0; s->GetSampleDuration(&d); f.seconds = (at + d) / 1e7;
    }
    return f;
}
static void Show(const Facts& f) { printf("         %ux%u, %d frames, %d key, %.2f s, steps of %.1f to %.1f ms\n", f.w, f.h, f.frames, f.keys, f.seconds, f.shortest * 1e3, f.longest * 1e3); }

// Grey pictures, each for the time it is told. Black ones are noise instead.
static void MakeVideo(const wchar_t* file, UINT w, UINT h, const int* ms, const BYTE* grey, int n) {
    ComPtr<IMFSinkWriter> s; ComPtr<IMFMediaType> o, i; DWORD st; LONGLONG at = 0;
    MFCreateSinkWriterFromURL(file, nullptr, nullptr, &s); MFCreateMediaType(&o); MFCreateMediaType(&i);
    for (IMFMediaType* t : {o.Get(), i.Get()}) { t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetUINT32(MF_MT_INTERLACE_MODE, 2); MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h); MFSetAttributeRatio(t, MF_MT_FRAME_RATE, 30, 1); MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1); }
    o->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264); o->SetUINT32(MF_MT_AVG_BITRATE, 6000000); i->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    s->AddStream(o.Get(), &st); s->SetInputMediaType(st, i.Get(), nullptr); s->BeginWriting();
    for (int k = 0; k < n; k++) {
        ComPtr<IMFMediaBuffer> b; ComPtr<IMFSample> m; BYTE* p; const DWORD size = w * h * 3 / 2;
        MFCreateMemoryBuffer(size, &b); b->Lock(&p, nullptr, nullptr); memset(p, grey[k], w * h); memset(p + w * h, 128, w * h / 2);
        if (!grey[k]) for (UINT x = 0; x < w * h; x++) p[x] = 16 + rand() % 220;
        b->Unlock(); b->SetCurrentLength(size);
        MFCreateSample(&m); m->AddBuffer(b.Get()); m->SetSampleTime(at); m->SetSampleDuration(ms[k] * 10000LL); at += ms[k] * 10000LL; s->WriteSample(st, m.Get());
    }
    s->Finalize();
}
static void Put(FILE* f, std::initializer_list<int> v) { for (int b : v) fputc(b, f); }
// 8x8, four colours, uncompressed LZW. Each part: left, top, side, colour, hundredths, disposal.
static void MakeGif(const wchar_t* file, const int (*part)[6], int n) {
    FILE* f = _wfopen(file, L"wb");
    fwrite("GIF89a", 6, 1, f); Put(f, {8, 0, 8, 0, 0x91, 0, 0, 0,0,0, 80,80,80, 160,160,160, 255,255,255});
    for (int k = 0; k < n; k++) {
        const int* p = part[k];
        Put(f, {0x21, 0xF9, 4, p[5] << 2, p[4] & 255, p[4] >> 8, 0, 0, 0x2C, p[0], 0, p[1], 0, p[2], 0, p[2], 0, 0, 2});
        unsigned bits = 0, have = 0; int bytes = 0; BYTE out[255];
        const auto code = [&](int c) { bits |= c << have; have += 3; while (have >= 8) { out[bytes++] = bits & 255; bits >>= 8; have -= 8; } };
        for (int i = 0; i < p[2] * p[2]; i++) { if (i % 2 == 0) code(4); code(p[3]); }      // a clear code every two pixels keeps codes at 3 bits
        code(5); if (have) out[bytes++] = bits & 255;
        fputc(bytes, f); fwrite(out, bytes, 1, f); fputc(0, f);
    }
    fputc(0x3B, f); fclose(f);
}

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (argc == 5) {
        const DWORD t = GetTickCount();
        const HRESULT hr = Import(argv[1], argv[2], {_wtoi(argv[3]), _wtoi(argv[4])}, Go);
        printf("%08lx in %lu ms\n", hr, GetTickCount() - t);
        if (SUCCEEDED(hr)) Show(Look(argv[2]));
        return FAILED(hr);
    }
    const wchar_t *in = L"bin\\import-in.mp4", *gif = L"bin\\import-in.gif", *out = L"bin\\import-out.mp4";
    int ms[90]; BYTE grey[90];
    for (int i = 0; i < 90; i++) { ms[i] = i % 3 ? 33 : 34; grey[i] = 40 + i * 2; }

    puts("video smaller than the monitor"); MakeVideo(in, 1280, 720, ms, grey, 90);
    Check(SUCCEEDED(Import(in, out, {2560, 1440}, Go)), "imported");
    Facts f = Look(out); Show(f);
    Check(SUCCEEDED(f.hr) && f.w == 1280 && f.h == 720, "H.264, not enlarged");
    Check(f.frames == 90 && abs(f.luma[0] - 40) < 4 && abs(f.luma[89] - 218) < 4, "every frame, with its brightness");
    Check(f.keys >= 3, "a key frame every second");
    puts("video larger than the monitor"); MakeVideo(in, 1920, 1080, ms, grey, 90);
    Check(SUCCEEDED(Import(in, out, {1280, 1024}, Go)), "imported");
    f = Look(out); Show(f);
    Check(f.h == 1024 && f.w == 1820, "just enough to fill a monitor of another shape");
    puts("video as busy as it gets"); { const BYTE noise[60] = {}; MakeVideo(in, 640, 360, ms, noise, 60); }
    Check(SUCCEEDED(Import(in, out, {2560, 1440}, Go)), "imported");
    WIN32_FILE_ATTRIBUTE_DATA d = {}; GetFileAttributesExW(out, GetFileExInfoStandard, &d);
    printf("         %.1f Mb/s\n", d.nFileSizeLow * 8 / 2e6); Check(d.nFileSizeLow * 8 / 2e6 > 4, "it gets more than the 2 Mb/s of its size");
    puts("irregular video: 500 ms, 100 ms and 1400 ms"); { const int m[] = {500, 100, 1400}; const BYTE g[] = {50, 120, 200}; MakeVideo(in, 640, 360, m, g, 3); }
    Check(SUCCEEDED(Import(in, out, {1920, 1080}, Go)), "imported");
    f = Look(out); Show(f);
    Check(fabs(f.seconds - 2) < 0.15 && f.longest - f.shortest < 0.002, "same length, constant rate");
    const double fps = f.frames / f.seconds;
    Check(abs(f.luma[int(0.3 * fps)] - 50) < 5 && abs(f.luma[int(0.55 * fps)] - 120) < 9 && abs(f.luma[int(1.5 * fps)] - 200) < 5, "each picture at its time");
    puts("cancelled"); MakeVideo(in, 1280, 720, ms, grey, 90);
    Check(Import(in, out, {2560, 1440}, Stop) == E_ABORT && GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES, "stops and leaves nothing");
    puts("not a video"); { FILE* x = _wfopen(in, L"wb"); fputs("hello", x); fclose(x); }
    Check(FAILED(Import(in, out, {2560, 1440}, Go)) && GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES, "fails and leaves nothing");

    puts("GIF: 200 ms grey, 100 ms with a white square, 300 ms after going back");
    const int parts[][6] = {{0, 0, 8, 1, 20, 1}, {2, 2, 4, 3, 10, 3}, {0, 0, 2, 2, 30, 1}};
    MakeGif(gif, parts, 3);
    Check(SUCCEEDED(Import(gif, out, {2560, 1440}, Go)), "imported");
    f = Look(out); Show(f);
    Check(f.w == 360 && f.h == 360, "enlarged in whole steps");
    Check(fabs(f.seconds - 4.2) < 0.05 && fabs(f.frames / f.seconds - 10) < 0.2, "seven turns at 10 frames per second");
    const auto alike = [](int a, int b) { return abs(a - b) < 8; };               // 80 -> 85, 255 -> 235 in video range
    Check(alike(f.luma[0], 85) && alike(f.luma[1], 85) && alike(f.luma[2], 235) && alike(f.luma[3], 85) && alike(f.luma[5], 85) && alike(f.luma[6], 85) && alike(f.luma[8], 235),
          "each picture at its time, and the square is taken away");
    for (auto* x : {in, gif, out}) DeleteFileW(x);
    printf("failures=%d END\n", g_failed);
    return g_failed;
}
