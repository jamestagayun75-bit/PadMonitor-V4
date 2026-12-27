// PadMonitor V4 host (Windows 11).
// Captures the Virtual Display Driver monitor with DXGI Desktop Duplication, converts it to NV12 on the GPU,
// encodes H.264 with a hardware Media Foundation encoder (NVIDIA NVENC or Intel Quick Sync) and streams the
// packets to the Xiaomi Pad over USB (adb forward -> 127.0.0.1:27183).
//
// Packet format (big-endian, read by FrameStreamClient.kt):
//   int32 size | int64 pts (microseconds) | uint8 flags (bit0 = keyframe) | size bytes of Annex-B H.264

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <oaidl.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <initguid.h>
#include <codecapi.h>
#ifdef _MSC_VER
#include <icodecapi.h>
#endif
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

// D3D11_BIND_VIDEO_ENCODER is an enum value in the Windows SDK, not a macro.
// #ifndef therefore does not detect it; the correct SDK value is 0x400.
#ifndef PADMONITOR_D3D11_BIND_VIDEO_ENCODER_VALUE
#define PADMONITOR_D3D11_BIND_VIDEO_ENCODER_VALUE 0x400
#endif
#undef D3D11_BIND_VIDEO_ENCODER
#define D3D11_BIND_VIDEO_ENCODER PADMONITOR_D3D11_BIND_VIDEO_ENCODER_VALUE

#define LOG_ERR(msg, hr) std::cerr << "[ERR] " << (msg) << " (0x" << std::hex << (hr) << std::dec << ")\n"

struct Options {
    UINT width = 1280;
    UINT height = 800;
    UINT fps = 60;
    UINT bitrateKbps = 8000;
    std::string encoder = "auto";  // nvenc | intel | auto
    int outputIndex = -1;          // -1 = auto-detect the extra (non-primary) display
    uint16_t port = 27183;
};

struct Target {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    DXGI_OUTPUT_DESC desc{};
};

struct SockGuard {
    SOCKET s;
    ~SockGuard() { closesocket(s); }
};

static bool ParseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> std::string { return (i + 1 < argc) ? std::string(argv[++i]) : std::string(); };
        if (a == "--width") o.width = static_cast<UINT>(std::atoi(val().c_str()));
        else if (a == "--height") o.height = static_cast<UINT>(std::atoi(val().c_str()));
        else if (a == "--fps") o.fps = static_cast<UINT>(std::atoi(val().c_str()));
        else if (a == "--bitrate") o.bitrateKbps = static_cast<UINT>(std::atoi(val().c_str()));
        else if (a == "--encoder") o.encoder = val();
        else if (a == "--output") o.outputIndex = std::atoi(val().c_str());
        else if (a == "--port") o.port = static_cast<uint16_t>(std::atoi(val().c_str()));
        else { std::cerr << "Unknown option: " << a << "\n"; return false; }
    }
    if (o.width == 0 || o.height == 0 || (o.width % 2) || (o.height % 2) || o.fps == 0) {
        std::cerr << "Width/height must be even and fps must be above 0.\n";
        return false;
    }
    if (o.encoder != "nvenc" && o.encoder != "intel" && o.encoder != "auto") {
        std::cerr << "--encoder must be nvenc, intel or auto.\n";
        return false;
    }
    return true;
}

// Finds the extra (non-primary, attached) display. The Virtual Display Driver shows up here.
static bool FindVirtualOutput(int forced, Target& t) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

    std::vector<Target> cands;
    std::vector<int> scores;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 ad1{};
        ad->GetDesc1(&ad1);
        std::wstring adName = ad1.Description;

        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC d{};
            out->GetDesc(&d);
            if (!d.AttachedToDesktop) continue;
            bool isPrimary = d.DesktopCoordinates.left == 0 && d.DesktopCoordinates.top == 0;
            if (isPrimary) continue;

            Target c;
            c.adapter = ad;
            c.output = out;
            c.desc = d;
            cands.push_back(c);
            scores.push_back(adName.find(L"NVIDIA") != std::wstring::npos ? 2 : 1);
            std::wcout << L"  extra display #" << cands.size() - 1 << L": " << d.DeviceName
                       << L" on " << adName << L"\n";
        }
    }

    if (cands.empty()) {
        std::cerr << "[ERR] No extra display found. Install the Virtual Display Driver and set Display to Extend.\n";
        return false;
    }

    size_t pick = 0;
    if (forced >= 0) {
        if (static_cast<size_t>(forced) >= cands.size()) {
            std::cerr << "[ERR] --output " << forced << " does not exist.\n";
            return false;
        }
        pick = static_cast<size_t>(forced);
    } else {
        for (size_t i = 1; i < cands.size(); ++i) {
            if (scores[i] > scores[pick]) pick = i;
        }
    }
    t = cands[pick];
    std::wcout << L"  using extra display #" << pick << L"\n";
    return true;
}

// Picks a hardware H.264 encoder: NVENC for "nvenc", Quick Sync for "intel", NVENC first for "auto".
static bool CreateEncoder(const std::string& pref, ComPtr<IMFTransform>& out) {
    MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, MFVideoFormat_H264};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                           &inInfo, &outInfo, &acts, &count);
    if (FAILED(hr) || count == 0) {
        std::cerr << "[ERR] No hardware H.264 encoder found.\n";
        return false;
    }

    std::vector<ComPtr<IMFActivate>> list;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IMFActivate> a;
        a.Attach(acts[i]);
        list.push_back(a);
    }
    CoTaskMemFree(acts);

    int best = -1;
    int bestScore = -1;
    for (size_t i = 0; i < list.size(); ++i) {
        WCHAR* nameW = nullptr;
        UINT32 len = 0;
        list[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &nameW, &len);
        std::wstring name = nameW ? nameW : L"";
        CoTaskMemFree(nameW);

        bool isNv = name.find(L"NVIDIA") != std::wstring::npos;
        bool isIntel = name.find(L"Intel") != std::wstring::npos;
        int score = -1;
        if (pref == "nvenc") score = isNv ? 10 : -1;
        else if (pref == "intel") score = isIntel ? 10 : -1;
        // The virtual display is commonly hosted by Intel UHD on hybrid laptops.
        // Prefer Quick Sync so the encoder and capture device use the same GPU.
        else score = isIntel ? 9 : (isNv ? 8 : 1);

        std::wcout << L"  encoder candidate: " << name << L"\n";
        if (score >= 0 && score > bestScore) {
            bestScore = score;
            best = static_cast<int>(i);
        }
    }

    if (best < 0) {
        std::cerr << "[ERR] No hardware encoder matches --encoder " << pref << ".\n";
        return false;
    }
    hr = list[best]->ActivateObject(IID_PPV_ARGS(&out));
    if (FAILED(hr)) { LOG_ERR("ActivateObject", hr); return false; }
    return true;
}

static bool ConfigureEncoder(IMFTransform* mft, IMFDXGIDeviceManager* dm, const Options& o) {
    ComPtr<IMFAttributes> attr;
    if (SUCCEEDED(mft->GetAttributes(&attr)) && attr) {
        attr->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        attr->SetUINT32(MF_LOW_LATENCY, TRUE);
    }

    HRESULT hr = mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dm));
    if (FAILED(hr)) { LOG_ERR("SET_D3D_MANAGER", hr); return false; }

    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, o.bitrateKbps * 1000);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, o.width, o.height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, o.fps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    hr = mft->SetOutputType(0, outType.Get(), 0);
    if (FAILED(hr)) { LOG_ERR("SetOutputType(H264)", hr); return false; }

    ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, o.width, o.height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, o.fps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    hr = mft->SetInputType(0, inType.Get(), 0);
    if (FAILED(hr)) { LOG_ERR("SetInputType(NV12)", hr); return false; }

    // Low-latency rate control. Not all encoders expose these, so failures are ignored.
    ComPtr<ICodecAPI> codec;
    static const GUID kIidCodecApi = {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};
    if (SUCCEEDED(mft->QueryInterface(kIidCodecApi, reinterpret_cast<void**>(codec.GetAddressOf()))) && codec) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = eAVEncCommonRateControlMode_CBR;
        codec->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);
        v.ulVal = o.bitrateKbps * 1000;
        codec->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
        v.ulVal = o.fps;  // one keyframe per second
        codec->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
        v = {};
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codec->SetValue(&CODECAPI_AVLowLatencyMode, &v);
    }
    return true;
}

static bool SendAll(SOCKET s, const void* data, size_t len) {
    const char* p = static_cast<const char*>(data);
    while (len > 0) {
        int chunk = static_cast<int>(std::min<size_t>(len, 1u << 20));
        int n = send(s, p, chunk, 0);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

static bool SendPacket(SOCKET s, const BYTE* data, DWORD len, int64_t ptsUs, bool keyframe) {
    uint8_t h[13];
    uint32_t sz = htonl(len);
    std::memcpy(h, &sz, 4);
    uint64_t p = static_cast<uint64_t>(ptsUs);
    for (int i = 0; i < 8; ++i) h[4 + i] = static_cast<uint8_t>(p >> (56 - 8 * i));
    h[12] = keyframe ? 1 : 0;
    return SendAll(s, h, sizeof(h)) && SendAll(s, data, len);
}

// Runs one connection: connect to the Pad, capture, encode, send. Returns when anything fails.
static bool RunSession(const Options& o) {
    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) return false;
    SockGuard guard{sock};

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(o.port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) return false;

    BOOL nodelay = TRUE;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    std::cout << "\n[USB] Connected to Pad.\n";

    Target t;
    if (!FindVirtualOutput(o.outputIndex, t)) return false;
    UINT srcW = static_cast<UINT>(t.desc.DesktopCoordinates.right - t.desc.DesktopCoordinates.left);
    UINT srcH = static_cast<UINT>(t.desc.DesktopCoordinates.bottom - t.desc.DesktopCoordinates.top);

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl{};
    HRESULT hr = D3D11CreateDevice(t.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) { LOG_ERR("D3D11CreateDevice", hr); return false; }

    ComPtr<IDXGIOutput1> out1;
    hr = t.output.As(&out1);
    if (FAILED(hr)) { LOG_ERR("IDXGIOutput1", hr); return false; }
    ComPtr<IDXGIOutputDuplication> dup;
    hr = out1->DuplicateOutput(dev.Get(), &dup);
    if (FAILED(hr)) { LOG_ERR("DuplicateOutput (is the display in Extend mode?)", hr); return false; }

    ComPtr<ID3D11VideoDevice> vdev;
    ComPtr<ID3D11VideoContext> vctx;
    dev.As(&vdev);
    ctx.As(&vctx);

    // BGRA copy of the captured desktop (the duplication texture is only valid until ReleaseFrame).
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = srcW;
    sd.Height = srcH;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_DEFAULT;
    sd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> srcCopy;
    hr = dev->CreateTexture2D(&sd, nullptr, &srcCopy);
    if (FAILED(hr)) { LOG_ERR("CreateTexture2D(src)", hr); return false; }

    // GPU colour conversion BGRA -> NV12 and scaling to the target mode, via the video processor.
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC vpd{};
    vpd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    vpd.InputWidth = srcW;
    vpd.InputHeight = srcH;
    vpd.OutputWidth = o.width;
    vpd.OutputHeight = o.height;
    vpd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    ComPtr<ID3D11VideoProcessorEnumerator> en;
    hr = vdev->CreateVideoProcessorEnumerator(&vpd, &en);
    if (FAILED(hr)) { LOG_ERR("CreateVideoProcessorEnumerator", hr); return false; }
    ComPtr<ID3D11VideoProcessor> vp;
    hr = vdev->CreateVideoProcessor(en.Get(), 0, &vp);
    if (FAILED(hr)) { LOG_ERR("CreateVideoProcessor", hr); return false; }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> inView;
    hr = vdev->CreateVideoProcessorInputView(srcCopy.Get(), en.Get(), &ivd, &inView);
    if (FAILED(hr)) { LOG_ERR("CreateVideoProcessorInputView", hr); return false; }

    // Ring of NV12 textures handed to the encoder (GPU memory, no CPU copy).
    constexpr int kPool = 4;
    D3D11_TEXTURE2D_DESC nd{};
    nd.Width = o.width;
    nd.Height = o.height;
    nd.MipLevels = 1;
    nd.ArraySize = 1;
    nd.Format = DXGI_FORMAT_NV12;
    nd.SampleDesc.Count = 1;
    nd.Usage = D3D11_USAGE_DEFAULT;
    nd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_VIDEO_ENCODER;
    ComPtr<ID3D11Texture2D> nv12[kPool];
    ComPtr<ID3D11VideoProcessorOutputView> outView[kPool];
    for (int i = 0; i < kPool; ++i) {
        hr = dev->CreateTexture2D(&nd, nullptr, &nv12[i]);
        if (FAILED(hr)) { LOG_ERR("CreateTexture2D(NV12)", hr); return false; }
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
        ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        hr = vdev->CreateVideoProcessorOutputView(nv12[i].Get(), en.Get(), &ovd, &outView[i]);
        if (FAILED(hr)) { LOG_ERR("CreateVideoProcessorOutputView", hr); return false; }
    }

    UINT token = 0;
    ComPtr<IMFDXGIDeviceManager> dm;
    MFCreateDXGIDeviceManager(&token, &dm);
    dm->ResetDevice(dev.Get(), token);

    ComPtr<IMFTransform> mft;
    if (!CreateEncoder(o.encoder, mft)) return false;
    if (!ConfigureEncoder(mft.Get(), dm.Get(), o)) return false;

    ComPtr<IMFMediaEventGenerator> eg;
    mft.As(&eg);
    MFT_OUTPUT_STREAM_INFO osi{};
    mft->GetOutputStreamInfo(0, &osi);
    bool providesSamples =
        (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    std::cout << "[STREAM] " << srcW << "x" << srcH << " -> " << o.width << "x" << o.height << " @ "
              << o.fps << " Hz, H.264, " << o.bitrateKbps << " kbps\n";

    int needInput = 0;
    uint64_t frameIdx = 0;
    const LONGLONG frameDur = static_cast<LONGLONG>(10000000ULL / o.fps);

    // Sends every encoded packet that is ready.
    auto drain = [&]() -> bool {
        for (;;) {
            MFT_OUTPUT_DATA_BUFFER ob{};
            ob.dwStreamID = 0;
            ComPtr<IMFSample> own;
            if (!providesSamples) {
                MFCreateSample(&own);
                ComPtr<IMFMediaBuffer> mb;
                MFCreateMemoryBuffer(osi.cbSize, &mb);
                own->AddBuffer(mb.Get());
                ob.pSample = own.Get();
            }
            DWORD status = 0;
            HRESULT h = mft->ProcessOutput(0, 1, &ob, &status);
            ComPtr<IMFSample> s = own;
            if (providesSamples) s.Attach(ob.pSample);
            if (ob.pEvents) ob.pEvents->Release();

            if (h == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            if (FAILED(h)) { LOG_ERR("ProcessOutput", h); return false; }
            if (!s) continue;

            ComPtr<IMFMediaBuffer> cb;
            s->ConvertToContiguousBuffer(&cb);
            BYTE* p = nullptr;
            DWORD len = 0;
            cb->Lock(&p, nullptr, &len);
            LONGLONG st = 0;
            s->GetSampleTime(&st);
            UINT32 cleanPoint = 0;
            s->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint);
            bool ok = SendPacket(sock, p, len, st / 10, cleanPoint != 0);
            cb->Unlock();
            if (!ok) return false;
        }
    };

    // Handles encoder events without blocking: NeedInput grants one input, HaveOutput drains packets.
    auto pump = [&]() -> bool {
        for (;;) {
            ComPtr<IMFMediaEvent> ev;
            if (FAILED(eg->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev)) || !ev) break;
            MediaEventType type = MEUnknown;
            ev->GetType(&type);
            if (type == METransformNeedInput) {
                ++needInput;
            } else if (type == METransformHaveOutput) {
                if (!drain()) return false;
            }
        }
        return true;
    };

    for (;;) {
        if (!pump()) return false;

        ComPtr<IDXGIResource> res;
        DXGI_OUTDUPL_FRAME_INFO fi{};
        hr = dup->AcquireNextFrame(2, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) return false;  // e.g. mode change or access lost: restart the session

        bool fresh = fi.LastPresentTime.QuadPart != 0 && res;
        if (fresh) {
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(res.As(&tex))) ctx->CopyResource(srcCopy.Get(), tex.Get());
        }
        dup->ReleaseFrame();
        if (!fresh || needInput <= 0) continue;  // unchanged desktop, or encoder busy: drop to keep latency low

        int idx = static_cast<int>(frameIdx % kPool);
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = inView.Get();
        hr = vctx->VideoProcessorBlt(vp.Get(), outView[idx].Get(), 0, 1, &stream);
        if (FAILED(hr)) { LOG_ERR("VideoProcessorBlt", hr); return false; }

        ComPtr<IMFSample> sample;
        MFCreateSample(&sample);
        ComPtr<IMFMediaBuffer> buf;
        MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), nv12[idx].Get(), 0, FALSE, &buf);
        sample->AddBuffer(buf.Get());
        sample->SetSampleTime(static_cast<LONGLONG>(frameIdx) * frameDur);
        sample->SetSampleDuration(frameDur);

        hr = mft->ProcessInput(0, sample.Get(), 0);
        if (SUCCEEDED(hr)) --needInput;
        ++frameIdx;
        if (!pump()) return false;
    }
}

int main(int argc, char** argv) {
    Options o;
    if (!ParseArgs(argc, argv, o)) return 1;

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);

    std::cout << "===================================================\n";
    std::cout << "  PadMonitor V4 Host (Lenovo LOQ -> Xiaomi Pad 5)\n";
    std::cout << "  Mode " << o.width << "x" << o.height << " @ " << o.fps << " Hz | encoder " << o.encoder << "\n";
    std::cout << "===================================================\n";

    for (;;) {
        if (!RunSession(o)) {
            std::cout << "[USB] Waiting for Pad (is the app open and adb forward active?)...\r" << std::flush;
            std::this_thread::sleep_for(1s);
        } else {
            std::cout << "[USB] Session ended. Reconnecting...\n";
            std::this_thread::sleep_for(500ms);
        }
    }
}
