#include "mfencoder.h"
#include "protocol.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <codecapi.h>
#include <wrl/client.h>
#include <QScopeGuard>
#include <QThread>
#include <algorithm>
#include <bit>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace codec {
struct MfCpuEncoder::Impl {
    // Keep the application loadable without the Windows media components.
    HMODULE dll = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    template<typename T> T resolve(const char *symbol) const
    {
        return dll ? std::bit_cast<T>(GetProcAddress(dll, symbol)) : nullptr;
    }
    decltype(&MFStartup) startup = resolve<decltype(startup)>("MFStartup");
    decltype(&MFShutdown) shutdown = resolve<decltype(shutdown)>("MFShutdown");
    decltype(&MFCreateSample) sample = resolve<decltype(sample)>("MFCreateSample");
    decltype(&MFCreateMemoryBuffer) buffer = resolve<decltype(buffer)>("MFCreateMemoryBuffer");
    decltype(&MFCreateMediaType) mediaType = resolve<decltype(mediaType)>("MFCreateMediaType");
    ComPtr<IMFTransform> encoder;
    ComPtr<IMFMediaBuffer> output;
    bool com = false, started = false;
    int width = 0, height = 0, fps = 0;
    LONGLONG index = 0;

    ~Impl()
    {
        output.Reset();
        encoder.Reset();
        if (started) shutdown();
        if (com) CoUninitialize();
        if (dll) FreeLibrary(dll);
    }

    bool setType(bool compressed, int kbps)
    {
        ComPtr<IMFMediaType> type;
        if (FAILED(mediaType(type.GetAddressOf())) ||
            FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
            FAILED(type->SetGUID(MF_MT_SUBTYPE, compressed ? MFVideoFormat_H264 : MFVideoFormat_NV12)) ||
            FAILED(MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width, height)) ||
            FAILED(MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps, 1)) ||
            FAILED(MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) ||
            FAILED(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive))) return false;
        if (!compressed) return SUCCEEDED(encoder->SetInputType(0, type.Get(), 0));
        return SUCCEEDED(type->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000)) &&
               SUCCEEDED(type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base)) &&
               SUCCEEDED(encoder->SetOutputType(0, type.Get(), 0));
    }
};

MfCpuEncoder::MfCpuEncoder() = default;
MfCpuEncoder::~MfCpuEncoder() = default;

bool MfCpuEncoder::open(QSize size, int fps, int kbps)
{
    d = std::make_unique<Impl>();
    if (!d->startup || !d->shutdown || !d->sample || !d->buffer || !d->mediaType) return false;
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    d->com = SUCCEEDED(hr);
    if ((!d->com && hr != RPC_E_CHANGED_MODE) || FAILED(d->startup(MF_VERSION, MFSTARTUP_LITE)))
        return false;
    d->started = true;
    if (FAILED(CoCreateInstance(__uuidof(CMSH264EncoderMFT), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(d->encoder.GetAddressOf())))) return false;
    ComPtr<ICodecAPI> api;
    if (FAILED(d->encoder->QueryInterface(IID_ICodecAPI, reinterpret_cast<void **>(api.GetAddressOf()))))
        return false;
    VARIANT lowLatency{};
    lowLatency.vt = VT_BOOL;
    lowLatency.boolVal = VARIANT_TRUE;
    const GUID lowLatencyMode{STATIC_CODECAPI_AVLowLatencyMode};
    if (FAILED(api->SetValue(&lowLatencyMode, &lowLatency))) return false;
    const auto option = [&](GUID key, ULONG n) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = n;
        api->SetValue(&key, &v); // Optional tuning varies by Windows version.
    };
    option({STATIC_CODECAPI_AVEncCommonRateControlMode}, eAVEncCommonRateControlMode_CBR);
    option({STATIC_CODECAPI_AVEncCommonQualityVsSpeed}, 10);
    option({STATIC_CODECAPI_AVEncMPVDefaultBPictureCount}, 0);
    option({STATIC_CODECAPI_AVEncMPVGOPSize}, 2 * fps);
    option({STATIC_CODECAPI_AVEncNumWorkerThreads}, std::clamp(QThread::idealThreadCount() / 2, 1, 6));
    d->width = size.width();
    d->height = size.height();
    d->fps = fps;
    MFT_OUTPUT_STREAM_INFO info{};
    return d->setType(true, kbps) && d->setType(false, kbps) &&
        SUCCEEDED(d->encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
        SUCCEEDED(d->encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0)) &&
        SUCCEEDED(d->encoder->GetOutputStreamInfo(0, &info)) &&
        !(info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) && info.cbSize &&
        info.cbSize <= 16 * 1024 * 1024 && SUCCEEDED(d->buffer(info.cbSize, d->output.GetAddressOf()));
}

QByteArray MfCpuEncoder::encode(const uchar *y, int yStride, const uchar *uv, int uvStride)
{
    // The MFT may retain an input sample. Copy the two NV12 planes into its
    // own contiguous buffer, excluding any padding added by swscale.
    if (!d || !d->output || !y || !uv || yStride < d->width || uvStride < d->width) return {};
    ComPtr<IMFSample> input, output;
    ComPtr<IMFMediaBuffer> buffer;
    const DWORD size = d->width * d->height * 3 / 2;
    BYTE *dst = nullptr;
    if (FAILED(d->sample(input.GetAddressOf())) || FAILED(d->sample(output.GetAddressOf())) ||
        FAILED(d->buffer(size, buffer.GetAddressOf())) || FAILED(buffer->Lock(&dst, nullptr, nullptr)))
        return {};
    for (int i = 0; i < d->height; ++i)
        std::memcpy(dst + i * d->width, y + i * yStride, d->width);
    dst += d->height * d->width;
    for (int i = 0; i < d->height / 2; ++i)
        std::memcpy(dst + i * d->width, uv + i * uvStride, d->width);
    const auto time = d->index * 10000000 / d->fps;
    const auto next = ++d->index * 10000000 / d->fps;
    if (FAILED(buffer->Unlock()) || FAILED(buffer->SetCurrentLength(size)) ||
        FAILED(input->AddBuffer(buffer.Get())) || FAILED(input->SetSampleTime(time)) ||
        FAILED(input->SetSampleDuration(next - time)) ||
        FAILED(d->output->SetCurrentLength(0)) || FAILED(output->AddBuffer(d->output.Get())) ||
        FAILED(d->encoder->ProcessInput(0, input.Get(), 0))) return {};
    MFT_OUTPUT_DATA_BUFFER result{};
    result.pSample = output.Get();
    DWORD status = 0;
    const auto hr = d->encoder->ProcessOutput(0, 1, &result, &status);
    if (result.pEvents) result.pEvents->Release();
    if (FAILED(hr) || (result.dwStatus & MFT_OUTPUT_DATA_BUFFER_INCOMPLETE)) return {};
    DWORD bytes = 0;
    if (FAILED(d->output->Lock(&dst, nullptr, &bytes))) return {};
    const auto unlock = qScopeGuard([&] { d->output->Unlock(); });
    if (!bytes || bytes > wire::MaxJpeg) return {};
    return QByteArray(reinterpret_cast<const char *>(dst), bytes);
}
}
