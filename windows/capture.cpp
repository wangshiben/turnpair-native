// SPDX-License-Identifier: MIT
// 自研桌面采集和媒体发送组件，仅使用 Windows 系统 API，无 GameStream、Sunshine、FFmpeg、x264 或 Moonlight 代码及依赖。
#ifndef UNICODE
#define UNICODE
#endif
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <codecapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <emmintrin.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

template <class T> class Com {
  T *p = nullptr;

public:
  ~Com() {
    reset();
  }
  T *get() const {
    return p;
  }
  T *operator->() const {
    return p;
  }
  T **out() {
    reset();
    return &p;
  }
  void reset() {
    if (p)
      p->Release();
    p = nullptr;
  }
};
static void check(HRESULT r) {
  if (FAILED(r))
    throw r;
}
static std::atomic<bool> running{true}, keyRequested{true};
static std::atomic<unsigned> requestedBitrate{0};
static uint64_t micros() {
  LARGE_INTEGER n, f;
  QueryPerformanceCounter(&n);
  QueryPerformanceFrequency(&f);
  return uint64_t(n.QuadPart / f.QuadPart) * 1000000 +
         uint64_t(n.QuadPart % f.QuadPart) * 1000000 / uint64_t(f.QuadPart);
}
static std::wstring wide(const std::string &s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  std::wstring w(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
  w.resize(n - 1);
  return w;
}
static void be16(unsigned char *p, unsigned n) {
  p[0] = n >> 8;
  p[1] = n;
}
static void be32(unsigned char *p, unsigned n) {
  for (int i = 3; i >= 0; --i) {
    p[i] = n;
    n >>= 8;
  }
}
static void be64(unsigned char *p, uint64_t n) {
  for (int i = 7; i >= 0; --i) {
    p[i] = n;
    n >>= 8;
  }
}

class Transport {
  HINTERNET session = nullptr, connection = nullptr, socket = nullptr;
  std::mutex sendMutex;
  std::thread reader;

public:
  ~Transport() {
    running = false;
    if (socket)
      WinHttpWebSocketShutdown(socket, 1000, nullptr, 0);
    if (socket)
      WinHttpCloseHandle(socket);
    if (reader.joinable())
      reader.join();
    if (connection)
      WinHttpCloseHandle(connection);
    if (session)
      WinHttpCloseHandle(session);
  }
  void connect(const std::string &url, const std::string &token, const std::string &pin) {
    std::string httpUrl = url;
    if (httpUrl.rfind("wss://", 0) == 0)
      httpUrl.replace(0, 6, "https://");
    else if (httpUrl.rfind("ws://", 0) == 0)
      httpUrl.replace(0, 5, "http://");
    else
      throw E_INVALIDARG;
    const std::wstring u = wide(httpUrl);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = DWORD(-1);
    parts.dwUrlPathLength = DWORD(-1);
    if (!WinHttpCrackUrl(u.c_str(), 0, 0, &parts))
      throw HRESULT_FROM_WIN32(GetLastError());
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength),
        path(parts.lpszUrlPath, parts.dwUrlPathLength);
    session = WinHttpOpen(L"SharedDesktopCapture/1", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    if (!session)
      throw HRESULT_FROM_WIN32(GetLastError());
    WinHttpSetTimeouts(session, 5000, 5000, 700, 15000);
    connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    HINTERNET req =
        WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, nullptr, nullptr,
                           parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req)
      throw HRESULT_FROM_WIN32(GetLastError());
    // 无需在整机安装私有 CA。发送本次会话的采集端凭据前，先核验服务器的叶证书。
    if (parts.nScheme == INTERNET_SCHEME_HTTPS) {
      DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                    SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
      WinHttpSetOption(req, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
    }
    WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
    if (!WinHttpSendRequest(req, nullptr, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
      DWORD e = GetLastError();
      WinHttpCloseHandle(req);
      throw HRESULT_FROM_WIN32(e);
    }
    if (parts.nScheme == INTERNET_SCHEME_HTTPS) {
      PCCERT_CONTEXT cert = nullptr;
      DWORD size = sizeof(cert);
      unsigned char digest[32];
      DWORD length = 32;
      bool ok = WinHttpQueryOption(req, WINHTTP_OPTION_SERVER_CERT_CONTEXT, &cert, &size) && cert &&
                CryptHashCertificate2(L"SHA256", 0, nullptr, cert->pbCertEncoded, cert->cbCertEncoded,
                                      digest, &length);
      std::string actual;
      const char *hex = "0123456789abcdef";
      if (ok)
        for (unsigned char c : digest) {
          actual += hex[c >> 4];
          actual += hex[c & 15];
        }
      if (cert)
        CertFreeCertificateContext(cert);
      if (!ok || pin.size() != 64 || actual != pin) {
        WinHttpCloseHandle(req);
        throw E_ACCESSDENIED;
      }
    } else if (host != L"127.0.0.1" && host != L"localhost") {
      WinHttpCloseHandle(req);
      throw E_ACCESSDENIED;
    }
    socket = WinHttpWebSocketCompleteUpgrade(req, 0);
    WinHttpCloseHandle(req);
    if (!socket)
      throw HRESULT_FROM_WIN32(GetLastError());
    text("{\"token\":\"" + token + "\"}");
    reader = std::thread([this] {
      char buffer[4096];
      DWORD bytes;
      WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
      while (running) {
        DWORD e = WinHttpWebSocketReceive(socket, buffer, sizeof(buffer) - 1, &bytes, &type);
        if (e || type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
          running = false;
          break;
        }
        buffer[bytes] = 0;
        if (strstr(buffer, "keyframe"))
          keyRequested = true;
        unsigned bps;
        if (sscanf(buffer, "{\"type\":\"bitrate\",\"bps\":%u}", &bps) == 1 && bps >= 250000 &&
            bps <= 50000000)
          requestedBitrate = bps;
      }
    });
  }
  void send(const void *data, size_t size, WINHTTP_WEB_SOCKET_BUFFER_TYPE type) {
    std::lock_guard<std::mutex> lock(sendMutex);
    if (WinHttpWebSocketSend(socket, type, const_cast<void *>(data), DWORD(size))) {
      running = false;
      throw E_FAIL;
    }
  }
  void text(const std::string &s) {
    send(s.data(), s.size(), WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE);
  }
  void packet(int kind, bool key, unsigned width, unsigned height, uint64_t timestamp,
              unsigned sequence, const void *data, size_t size) {
    if (size > 4 * 1024 * 1024 - 24)
      throw E_INVALIDARG;
    std::vector<unsigned char> bytes(size + 24, 0);
    memcpy(bytes.data(), "SDM1", 4);
    bytes[4] = kind;
    bytes[5] = key ? 1 : 0;
    be16(bytes.data() + 6, width);
    be16(bytes.data() + 8, height);
    be64(bytes.data() + 12, timestamp);
    be32(bytes.data() + 20, sequence);
    memcpy(bytes.data() + 24, data, size);
    send(bytes.data(), bytes.size(), WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE);
  }
};

class Capture {
  int width, height, screenWidth, screenHeight;
  HDC screen = nullptr, dc = nullptr;
  HBITMAP bitmap = nullptr;
  HGDIOBJ old = nullptr;
  void *pixels = nullptr;
  Com<ID3D11Device> device;
  Com<ID3D11DeviceContext> context;
  Com<IDXGIOutputDuplication> duplication;
  Com<ID3D11Texture2D> staging;
  std::vector<unsigned char> baseline;
  std::vector<size_t> sourceOffsets;
  unsigned sourceWidth = 0;
  uint64_t lastProbe = 0, unchangedSince = 0;
  uint32_t lastDxgiHash = 0, lastGdiHash = 0;
  bool haveGdiProbe = false;

  uint32_t thumbnailHash(const unsigned char *image) const {
    uint32_t hash = 2166136261u;
    for (int y = 0; y < height; y += std::max(1, height / 36)) {
      for (int x = 0; x < width; x += std::max(1, width / 64)) {
        const auto *pixel = image + (y * width + x) * 4;
        hash = (hash ^ (pixel[0] | (pixel[1] << 8) | (pixel[2] << 16))) * 16777619u;
      }
    }
    return hash;
  }

  void checkFrozenImage() {
    const uint64_t now = micros();
    if (now - lastProbe < 400000)
      return;
    lastProbe = now;
    const auto captured = thumbnailHash(baseline.data());
    if (!unchangedSince || captured != lastDxgiHash) {
      lastDxgiHash = captured;
      unchangedSince = now;
      haveGdiProbe = false;
      return;
    }
    // 桌面静止时画面本就不变。仅当 DXGI 画面停滞、同一桌面的独立采样却发生变化时，才停止使用桌面复制。
    if (now - unchangedSince < 1200000)
      return;
    if (!StretchBlt(dc, 0, 0, width, height, screen, 0, 0, screenWidth, screenHeight,
                    SRCCOPY | CAPTUREBLT))
      return;
    GdiFlush();
    const auto current = thumbnailHash(static_cast<const unsigned char *>(pixels));
    if (haveGdiProbe && current != lastGdiHash)
      dxgi = false;
    lastGdiHash = current;
    haveGdiProbe = true;
  }

  // 从 1440p 缩至 720p 时取四个源像素的平均值。最近邻采样容易丢失细笔画，并使移动边缘闪烁。
  void scaleRow(const unsigned char *row, const unsigned char *nextRow, unsigned char *destination,
                unsigned inputWidth, bool halve) {
    if (halve) {
      for (int x = 0; x < width; x += 2) {
        const auto top = _mm_loadu_si128(reinterpret_cast<const __m128i *>(row + 8 * x));
        const auto bottom = _mm_loadu_si128(reinterpret_cast<const __m128i *>(nextRow + 8 * x));
        const auto columns = _mm_avg_epu8(top, bottom);
        const auto pairs = _mm_avg_epu8(columns, _mm_shuffle_epi32(columns, _MM_SHUFFLE(2, 3, 0, 1)));
        _mm_storel_epi64(reinterpret_cast<__m128i *>(destination + 4 * x),
                         _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 0, 2, 0)));
      }
    } else if (inputWidth == static_cast<unsigned>(width)) {
      memcpy(destination, row, width * 4);
    } else {
      for (int x = 0; x < width; ++x)
        memcpy(destination + x * 4, row + sourceOffsets[x], 4);
    }
  }

public:
  bool dxgi = false;
  Capture(int w, int h) : width(w), height(h), baseline(size_t(w) * h * 4, 0) {
    screenWidth = GetSystemMetrics(SM_CXSCREEN);
    screenHeight = GetSystemMetrics(SM_CYSCREEN);
    screen = GetDC(nullptr);
    dc = CreateCompatibleDC(screen);
    BITMAPINFO b{};
    b.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    b.bmiHeader.biWidth = w;
    b.bmiHeader.biHeight = -h;
    b.bmiHeader.biPlanes = 1;
    b.bmiHeader.biBitCount = 32;
    b.bmiHeader.biCompression = BI_RGB;
    bitmap = CreateDIBSection(screen, &b, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap)
      throw E_FAIL;
    old = SelectObject(dc, bitmap);
    SetStretchBltMode(dc, COLORONCOLOR);
    try {
      Com<IDXGIFactory1> factory;
      check(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(factory.out())));
      Com<IDXGIAdapter1> adapter;
      Com<IDXGIOutput> output;
      bool found = false;
      for (UINT a = 0; !found && factory->EnumAdapters1(a, adapter.out()) != DXGI_ERROR_NOT_FOUND;
           ++a) {
        for (UINT o = 0; adapter->EnumOutputs(o, output.out()) != DXGI_ERROR_NOT_FOUND; ++o) {
          DXGI_OUTPUT_DESC desc;
          output->GetDesc(&desc);
          if (desc.AttachedToDesktop && desc.DesktopCoordinates.left == 0 &&
              desc.DesktopCoordinates.top == 0) {
            found = true;
            break;
          }
        }
        if (found)
          break;
      }
      if (!found)
        throw E_FAIL;
      D3D_FEATURE_LEVEL feature;
      check(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                              device.out(), &feature, context.out()));
      Com<IDXGIOutput1> out;
      check(output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void **>(out.out())));
      check(out->DuplicateOutput(device.get(), duplication.out()));
      dxgi = true;
    } catch (...) {
      dxgi = false;
    }
  }
  ~Capture() {
    if (old)
      SelectObject(dc, old);
    if (bitmap)
      DeleteObject(bitmap);
    if (dc)
      DeleteDC(dc);
    if (screen)
      ReleaseDC(nullptr, screen);
  }
  void *frame() {
    if (dxgi) {
      DXGI_OUTDUPL_FRAME_INFO info{};
      Com<IDXGIResource> resource;
      HRESULT r = duplication->AcquireNextFrame(0, &info, resource.out());
      if (SUCCEEDED(r)) {
        try {
          Com<ID3D11Texture2D> texture;
          check(resource->QueryInterface(__uuidof(ID3D11Texture2D),
                                         reinterpret_cast<void **>(texture.out())));
          D3D11_TEXTURE2D_DESC desc;
          texture->GetDesc(&desc);
          if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            throw E_INVALIDARG;
          D3D11_TEXTURE2D_DESC previous{};
          if (staging.get())
            staging->GetDesc(&previous);
          if (previous.Width != desc.Width || previous.Height != desc.Height ||
              previous.Format != desc.Format) {
            desc.BindFlags = 0;
            desc.MiscFlags = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check(device->CreateTexture2D(&desc, nullptr, staging.out()));
          }
          if (sourceWidth != desc.Width) {
            sourceOffsets.resize(width);
            for (int x = 0; x < width; ++x)
              sourceOffsets[x] = (uint64_t(x) * desc.Width / width) * 4;
            sourceWidth = desc.Width;
          }
          context->CopyResource(staging.get(), texture.get());
          D3D11_MAPPED_SUBRESOURCE map;
          check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &map));
          const bool halve = desc.Width == unsigned(width * 2) && desc.Height == unsigned(height * 2);
          for (int y = 0; y < height; ++y) {
            const auto *row = static_cast<unsigned char *>(map.pData) +
                              (uint64_t(y) * desc.Height / height) * map.RowPitch;
            scaleRow(row, halve ? row + map.RowPitch : row, baseline.data() + y * width * 4, desc.Width,
                     halve);
          }
          context->Unmap(staging.get(), 0);
        } catch (...) {
          duplication->ReleaseFrame();
          dxgi = false;
        }
        if (dxgi)
          duplication->ReleaseFrame();
      } else if (r != DXGI_ERROR_WAIT_TIMEOUT)
        dxgi = false;
      if (dxgi)
        checkFrozenImage();
      if (dxgi)
        memcpy(pixels, baseline.data(), baseline.size());
    }
    if (!dxgi && !StretchBlt(dc, 0, 0, width, height, screen, 0, 0, screenWidth, screenHeight,
                             SRCCOPY | CAPTUREBLT))
      throw E_FAIL;
    // 桌面复制得到的图像与鼠标指针分离。按比例绘制指针，无需更改远端光标或注入输入事件。
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (GetCursorInfo(&cursor) && cursor.flags == CURSOR_SHOWING) {
      ICONINFO icon{};
      if (GetIconInfo(cursor.hCursor, &icon)) {
        DrawIconEx(dc, (cursor.ptScreenPos.x - int(icon.xHotspot)) * width / screenWidth,
                   (cursor.ptScreenPos.y - int(icon.yHotspot)) * height / screenHeight, cursor.hCursor,
                   32 * width / screenWidth, 32 * height / screenHeight, 0, nullptr, DI_NORMAL);
        if (icon.hbmMask)
          DeleteObject(icon.hbmMask);
        if (icon.hbmColor)
          DeleteObject(icon.hbmColor);
      }
    }
    GdiFlush();
    return pixels;
  }
};

static unsigned char clamp(int n) {
  return static_cast<unsigned char>(std::max(0, std::min(255, n)));
}
static void nv12(const unsigned char *bgra, unsigned char *out, int w, int h) {
  auto *uv = out + w * h;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const auto *p = bgra + (y * w + x) * 4;
      out[y * w + x] = clamp(((66 * p[2] + 129 * p[1] + 25 * p[0] + 128) >> 8) + 16);
    }
  for (int y = 0; y < h; y += 2)
    for (int x = 0; x < w; x += 2) {
      int r = 0, g = 0, b = 0;
      for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx) {
          const auto *p = bgra + ((y + dy) * w + x + dx) * 4;
          b += p[0];
          g += p[1];
          r += p[2];
        }
      r /= 4;
      g /= 4;
      b /= 4;
      uv[y / 2 * w + x] = clamp(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
      uv[y / 2 * w + x + 1] = clamp(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
    }
}

class Encoder {
  Com<IMFTransform> transform;
  Com<IMFMediaEventGenerator> events;
  Com<ICodecAPI> codec;
  int width, height, fps;
  bool async = false;
  unsigned inputRequests = 0, outputRequests = 0, sequence = 0;
  std::vector<unsigned char> parameterSets;
  std::deque<uint64_t> captureTimes;
  void property(const GUID &key, ULONG value, bool boolean = false) {
    if (!codec.get())
      return;
    VARIANT v;
    VariantInit(&v);
    v.vt = boolean ? VT_BOOL : VT_UI4;
    if (boolean)
      v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    else
      v.ulVal = value;
    codec->SetValue(&key, &v);
  }
  void configure(int bitrate) {
    Com<IMFAttributes> attrs;
    if (SUCCEEDED(transform->GetAttributes(attrs.out()))) {
      UINT32 value = 0;
      attrs->GetUINT32(MF_TRANSFORM_ASYNC, &value);
      async = value != 0;
      if (async)
        check(attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE));
      attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }
    if (async)
      check(transform->QueryInterface(__uuidof(IMFMediaEventGenerator),
                                      reinterpret_cast<void **>(events.out())));
    // ICodecAPI 公开的 COM 接口标识符，MinGW 头文件有声明，但库未导出该符号。
    static const GUID codecIID = {
        0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};
    transform->QueryInterface(codecIID, reinterpret_cast<void **>(codec.out()));
    property(CODECAPI_AVLowLatencyMode, 1, true);
    property(CODECAPI_AVEncCommonRealTime, 1, true);
    property(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    property(CODECAPI_AVEncMPVGOPSize, fps);
    property(CODECAPI_AVEncCommonMeanBitRate, bitrate);
    Com<IMFMediaType> out;
    check(MFCreateMediaType(out.out()));
    check(out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    check(out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264));
    check(out->SetUINT32(MF_MT_AVG_BITRATE, bitrate));
    check(out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    check(out->SetUINT32(MF_MT_MPEG2_PROFILE, 66));
    check(MFSetAttributeSize(out.get(), MF_MT_FRAME_SIZE, width, height));
    check(MFSetAttributeRatio(out.get(), MF_MT_FRAME_RATE, fps, 1));
    check(MFSetAttributeRatio(out.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    check(transform->SetOutputType(0, out.get(), 0));
    Com<IMFMediaType> in;
    check(MFCreateMediaType(in.out()));
    check(in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    check(in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    check(in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    check(MFSetAttributeSize(in.get(), MF_MT_FRAME_SIZE, width, height));
    check(MFSetAttributeRatio(in.get(), MF_MT_FRAME_RATE, fps, 1));
    check(MFSetAttributeRatio(in.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    check(transform->SetInputType(0, in.get(), 0));
    check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
  }
  void poll() {
    if (!async)
      return;
    for (int i = 0; i < 64; ++i) {
      Com<IMFMediaEvent> e;
      if (FAILED(events->GetEvent(MF_EVENT_FLAG_NO_WAIT, e.out())))
        break;
      MediaEventType type;
      e->GetType(&type);
      if (type == METransformNeedInput)
        ++inputRequests;
      if (type == METransformHaveOutput)
        ++outputRequests;
      HRESULT status;
      if (SUCCEEDED(e->GetStatus(&status)))
        check(status);
    }
  }

public:
  bool hardware = false;
  Encoder(int w, int h, int f, int bitrate) : width(w), height(h), fps(f) {
    IMFActivate **devices = nullptr;
    UINT32 count = 0;
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_NV12},
        out{MFMediaType_Video, MFVideoFormat_H264};
    if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                            MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &devices,
                            &count))) {
      for (UINT32 i = 0; i < count && !hardware; ++i) {
        try {
          check(devices[i]->ActivateObject(__uuidof(IMFTransform),
                                           reinterpret_cast<void **>(transform.out())));
          configure(bitrate);
          hardware = true;
        } catch (...) {
          transform.reset();
          events.reset();
          codec.reset();
          async = false;
          inputRequests = outputRequests = 0;
        }
      }
      for (UINT32 i = 0; i < count; ++i)
        devices[i]->Release();
      CoTaskMemFree(devices);
    }
    if (!hardware) {
      check(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                             __uuidof(IMFTransform), reinterpret_cast<void **>(transform.out())));
      configure(bitrate);
    }
  }
  bool ready() {
    poll();
    return !async || inputRequests > 0;
  }
  bool setBitrate(unsigned bitrate) {
    if (!codec.get())
      return false;
    VARIANT value{};
    value.vt = VT_UI4;
    value.ulVal = bitrate;
    return SUCCEEDED(codec->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &value));
  }
  void feed(const void *pixels, uint64_t time, uint64_t durationUs) {
    if (keyRequested.exchange(false))
      property(CODECAPI_AVEncVideoForceKeyFrame, 1);
    Com<IMFSample> sample;
    Com<IMFMediaBuffer> buffer;
    DWORD size = width * height * 3 / 2;
    check(MFCreateSample(sample.out()));
    check(MFCreateMemoryBuffer(size, buffer.out()));
    BYTE *p;
    check(buffer->Lock(&p, nullptr, nullptr));
    nv12(static_cast<const unsigned char *>(pixels), p, width, height);
    buffer->Unlock();
    buffer->SetCurrentLength(size);
    sample->AddBuffer(buffer.get());
    sample->SetSampleTime(LONGLONG(time * 10));
    sample->SetSampleDuration(LONGLONG(durationUs * 10));
    HRESULT hr = transform->ProcessInput(0, sample.get(), 0);
    if (hr != MF_E_NOTACCEPTING)
      check(hr);
    if (async && SUCCEEDED(hr) && inputRequests)
      --inputRequests;
    if (SUCCEEDED(hr)) {
      captureTimes.push_back(time);
      if (captureTimes.size() > 120)
        captureTimes.pop_front();
    }
  }
  void output(Transport &transport) {
    poll();
    for (int i = 0; i < 32 && (!async || outputRequests > 0); ++i) {
      MFT_OUTPUT_STREAM_INFO info{};
      check(transform->GetOutputStreamInfo(0, &info));
      Com<IMFSample> owned;
      Com<IMFMediaBuffer> memory;
      MFT_OUTPUT_DATA_BUFFER out{};
      if (!(info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
        check(MFCreateSample(owned.out()));
        check(MFCreateAlignedMemoryBuffer(std::max<DWORD>(info.cbSize, width * height * 3),
                                          info.cbAlignment, memory.out()));
        check(owned->AddBuffer(memory.get()));
        out.pSample = owned.get();
      }
      DWORD flags = 0;
      HRESULT hr = transform->ProcessOutput(0, 1, &out, &flags);
      if (out.pEvents)
        out.pEvents->Release();
      Com<IMFSample> provided;
      if (!owned.get() && out.pSample)
        *provided.out() = out.pSample;
      if (async && outputRequests)
        --outputRequests;
      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
        break;
      if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        Com<IMFMediaType> type;
        check(transform->GetOutputAvailableType(0, 0, type.out()));
        check(transform->SetOutputType(0, type.get(), 0));
        continue;
      }
      check(hr);
      if (!out.pSample)
        continue;
      Com<IMFMediaBuffer> bytes;
      check(out.pSample->ConvertToContiguousBuffer(bytes.out()));
      BYTE *data;
      DWORD length;
      check(bytes->Lock(&data, nullptr, &length));
      std::vector<unsigned char> frame(data, data + length);
      bytes->Unlock();
      LONGLONG timestamp = 0;
      out.pSample->GetSampleTime(&timestamp);
      UINT32 clean = 0;
      out.pSample->GetUINT32(MFSampleExtension_CleanPoint, &clean);
      // Windows H.264 MFT 输出 Annex B 格式。遇到其他封包格式直接拒绝，以免发送损坏的帧或引入外部复用器的代码。
      if (frame.size() < 4 || frame[0] || frame[1] ||
          (frame[2] != 1 && (frame[2] != 0 || frame[3] != 1)))
        throw MF_E_INVALIDMEDIATYPE;
      bool key = clean != 0, hasSps = false;
      for (size_t n = 0; n + 4 < frame.size(); ++n)
        if (!frame[n] && !frame[n + 1] && (frame[n + 2] == 1 || (!frame[n + 2] && frame[n + 3] == 1))) {
          size_t p = n + (frame[n + 2] == 1 ? 3 : 4);
          unsigned t = frame[p] & 31;
          if (t == 5)
            key = true;
          if (t == 7)
            hasSps = true;
        }
      if (hasSps) {
        parameterSets.clear();
        for (size_t n = 0; n + 4 < frame.size();) {
          if (frame[n] || frame[n + 1] || (frame[n + 2] != 1 && (frame[n + 2] || frame[n + 3] != 1))) {
            ++n;
            continue;
          }
          size_t p = n + (frame[n + 2] == 1 ? 3 : 4), end = p + 1;
          while (end + 3 < frame.size() &&
                 (frame[end] || frame[end + 1] ||
                  (frame[end + 2] != 1 && (frame[end + 2] || frame[end + 3] != 1))))
            ++end;
          if (end + 3 >= frame.size())
            end = frame.size();
          if ((frame[p] & 31) == 7 || (frame[p] & 31) == 8)
            parameterSets.insert(parameterSets.end(), frame.begin() + n, frame.begin() + end);
          n = end;
        }
      }
      if (key && !hasSps && !parameterSets.empty())
        frame.insert(frame.begin(), parameterSets.begin(), parameterSets.end());
      // 部分 MFT 会从流开始时重新计算样本时间戳。音频使用 QPC 时钟，因此编码器的时间原点不同时要还原采集时间。
      uint64_t captured = captureTimes.empty() ? micros() : captureTimes.front();
      if (!captureTimes.empty())
        captureTimes.pop_front();
      const uint64_t encoded = uint64_t(std::max<LONGLONG>(0, timestamp) / 10);
      if (encoded && std::max(captured, encoded) - std::min(captured, encoded) < 1000000)
        captured = encoded;
      transport.packet(1, key, width, height, captured, sequence++, frame.data(), frame.size());
    }
  }
};

static void audioLoop(Transport &transport) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  try {
    Com<IMMDeviceEnumerator> enumerator;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                           __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(enumerator.out())));
    Com<IMMDevice> device;
    check(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.out()));
    Com<IAudioClient> client;
    check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                           reinterpret_cast<void **>(client.out())));
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = 48000;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 4;
    format.nAvgBytesPerSec = 192000;
    check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                             AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                 AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                             200000, 0, &format, nullptr));
    Com<IAudioCaptureClient> capture;
    check(client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void **>(capture.out())));
    check(client->Start());
    unsigned seq = 0;
    while (running) {
      Sleep(5);
      UINT32 size = 0;
      check(capture->GetNextPacketSize(&size));
      while (size && running) {
        BYTE *p;
        UINT32 frames;
        DWORD flags;
        UINT64 position, qpc;
        check(capture->GetBuffer(&p, &frames, &flags, &position, &qpc));
        const size_t bytes = size_t(frames) * 4;
        const uint64_t captured = flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR
                                      ? micros() - uint64_t(frames) * 1000000 / 48000
                                      : qpc / 10;
        // 静音时无需发送 PCM 数据。下一个有声块沿用采集时间戳，其中包含经过的静音时长。
        if (bytes && bytes <= 19200 && !(flags & AUDCLNT_BUFFERFLAGS_SILENT))
          transport.packet(2, false, 48000, 2, captured, seq++, p, bytes);
        capture->ReleaseBuffer(frames);
        check(capture->GetNextPacketSize(&size));
      }
    }
    client->Stop();
  } catch (...) { /* 音频端点缺失或禁用时，视频应继续运行。 */
  }
  CoUninitialize();
}

class FrameTimer {
  // Windows 10 1803 及以上支持按句柄进行高精度等待。旧系统使用普通计时器，保持系统全局计时精度。
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2, TIMER_ALL_ACCESS);

public:
  FrameTimer() {
    if (!timer)
      timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    if (!timer)
      throw HRESULT_FROM_WIN32(GetLastError());
  }
  ~FrameTimer() {
    CloseHandle(timer);
  }
  void wait(uint64_t microseconds) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(microseconds * 10);
    if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
      throw HRESULT_FROM_WIN32(GetLastError());
    WaitForSingleObject(timer, INFINITE);
  }
};

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  HRESULT startup = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(startup))
    return 1;
  Transport transport;
  std::thread audio;
  const char *stage = "configuration";
  int exitCode = 0;
  try {
    SetProcessDPIAware();
    std::map<std::string, std::string> config;
    char line[2048];
    while (fgets(line, sizeof(line), stdin)) {
      std::string s(line);
      s.erase(s.find_last_not_of("\r\n") + 1);
      if (s == "start")
        break;
      auto at = s.find('=');
      if (at != std::string::npos)
        config[s.substr(0, at)] = s.substr(at + 1);
    }
    int width = std::stoi(config["width"]), height = std::stoi(config["height"]),
        fps = std::stoi(config["fps"]), bitrate = std::stoi(config["bitrate"]);
    if (width < 2 || width > 3840 || height < 2 || height > 2160 || width % 2 || height % 2 ||
        fps < 1 || fps > 120 || bitrate < 250000 || bitrate > 50000000 || config["token"].size() != 64)
      throw E_INVALIDARG;
    stage = "connect";
    transport.connect(config["url"], config["token"], config["pin"]);
    stage = "media-foundation";
    check(MFStartup(MF_VERSION));
    stage = "capture";
    Capture capture(width, height);
    stage = "encoder";
    Encoder encoder(width, height, fps, bitrate);
    transport.text(std::string("{\"type\":\"ready\",\"capture\":\"") + (capture.dxgi ? "dxgi" : "gdi") +
                   "\",\"encoder\":\"Windows Media Foundation H.264\",\"hardware\":" +
                   (encoder.hardware ? "true" : "false") + "}");
    if (config["audio"] == "1")
      audio = std::thread(audioLoop, std::ref(transport));
    stage = "stream";
    FrameTimer timer;
    uint64_t period = 1000000 / fps;
    const int minimumFps = std::min(fps, config["mode"] == "high-quality" ? 15 : 30);
    uint64_t next = micros();
    while (running) {
      encoder.output(transport);
      const unsigned bps = requestedBitrate.exchange(0);
      if (bps && bps <= unsigned(bitrate)) {
        const bool applied = encoder.setBitrate(bps);
        // 保持画面分辨率。链路带宽不足时降低采集帧率，让每帧有更多比特用于保留文字和边缘细节。
        const int targetFps = std::max(minimumFps, int(uint64_t(fps) * bps / bitrate));
        period = 1000000 / targetFps;
        transport.text("{\"type\":\"rate\",\"bps\":" + std::to_string(bps) + ",\"fps\":" +
                       std::to_string(targetFps) + ",\"applied\":" + (applied ? "true}" : "false}"));
      }
      const uint64_t now = micros();
      if (now < next) {
        timer.wait(next - now);
        continue;
      }
      if (!encoder.ready()) {
        timer.wait(1000);
        continue;
      }
      const bool wasDxgi = capture.dxgi;
      const void *pixels = capture.frame();
      if (wasDxgi && !capture.dxgi) {
        transport.text(std::string("{\"type\":\"ready\",\"capture\":\"gdi\",\"encoder\":\"Windows "
                                   "Media Foundation H.264\",\"hardware\":") +
                       (encoder.hardware ? "true}" : "false}"));
      }
      encoder.feed(pixels, now, period);
      // 调度器唤醒过晚时跳过已错过的时刻，继续按原节拍采集，避免每次唤醒后再额外等待一个完整帧周期。
      next += (1 + (now - next) / period) * period;
      encoder.output(transport);
    }
  } catch (HRESULT code) {
    exitCode = 1;
    try {
      char s[256];
      snprintf(s, sizeof(s), "{\"type\":\"error\",\"stage\":\"%s\",\"code\":%ld}", stage, long(code));
      transport.text(s);
    } catch (...) {
    }
  } catch (...) {
    exitCode = 1;
    try {
      transport.text("{\"type\":\"error\",\"stage\":\"configuration\"}");
    } catch (...) {
    }
  }
  running = false;
  if (audio.joinable())
    audio.join();
  MFShutdown();
  CoUninitialize();
  return exitCode;
}
