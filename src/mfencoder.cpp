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
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace codec {
int hrdBytes(int kbps, int fps, int durationMs, int ceiling)
{
    const int twoFrames = kbps * 250 / fps;
    return std::max(twoFrames, std::min(ceiling, kbps * durationMs / 8));
}

namespace {
// Only one event request can be outstanding. A timed-out callback can outlive
// the media worker, so it owns only its completion, never the transform.
class Completion final : public IMFAsyncCallback {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **object) override
    {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != IID_IUnknown && iid != IID_IMFAsyncCallback) return E_NOINTERFACE;
        *object = static_cast<IMFAsyncCallback *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto remaining = --refs;
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE GetParameters(DWORD *, DWORD *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult *value) override
    {
        ComPtr<IUnknown> state;
        ComPtr<IMFMediaEventGenerator> events;
        ComPtr<IMFMediaEvent> event;
        HRESULT status{};
        MediaEventType kind{};
        const bool ok = SUCCEEDED(value->GetState(state.GetAddressOf())) && state &&
            SUCCEEDED(state.As(&events)) && SUCCEEDED(events->EndGetEvent(value, event.GetAddressOf())) &&
            SUCCEEDED(event->GetStatus(&status)) && SUCCEEDED(status) && SUCCEEDED(event->GetType(&kind));
        std::lock_guard guard(lock);
        result = ok ? kind : MediaEventType(MEError);
        completed = true;
        ready.notify_one();
        return S_OK;
    }

    bool next(IMFMediaEventGenerator *events, std::chrono::steady_clock::time_point deadline,
              MediaEventType &kind)
    {
        if (FAILED(events->BeginGetEvent(this, events))) return false;
        std::unique_lock guard(lock);
        if (!ready.wait_until(guard, deadline, [this] { return completed; })) return false;
        completed = false;
        kind = result;
        return kind != MEError;
    }
private:
    std::atomic<ULONG> refs{1};
    std::mutex lock;
    std::condition_variable ready;
    MediaEventType result{};
    bool completed = false;
};
}

struct MfEncoder::Impl {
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
    decltype(&MFCreateAlignedMemoryBuffer) aligned = resolve<decltype(aligned)>("MFCreateAlignedMemoryBuffer");
    decltype(&MFCreateMediaType) mediaType = resolve<decltype(mediaType)>("MFCreateMediaType");
    ComPtr<IMFTransform> encoder;
    ComPtr<ICodecAPI> api;
    ComPtr<IMFActivate> activation;
    ComPtr<IMFMediaEventGenerator> events;
    ComPtr<Completion> completion;
    int inputs = 0;
    ComPtr<IMFMediaBuffer> output, direct;
    DWORD alignmentMask = 0;
    bool com = false, started = false, ready = false;
    bool refinement = false, hevc = false;
    int width = 0, height = 0, fps = 0;
    LONGLONG index = 0;

    ~Impl()
    {
        direct.Reset();
        output.Reset();
        if (activation) activation->ShutdownObject();
        completion.Reset();
        events.Reset();
        api.Reset();
        encoder.Reset();
        activation.Reset();
        if (started) shutdown();
        if (com) CoUninitialize();
        if (dll) FreeLibrary(dll);
    }

    QByteArray submit(IMFMediaBuffer *picture);

    bool openHardware()
    {
        const auto enumerate = resolve<decltype(&MFTEnumEx)>("MFTEnumEx");
        if (!enumerate) return false;
        const MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_NV12};
        const MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264};
        IMFActivate **devices = nullptr;
        UINT32 count = 0;
        if (FAILED(enumerate(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE |
                             MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &devices, &count))) return false;
        const auto release = qScopeGuard([&] {
            for (UINT32 i = 0; i < count; ++i) devices[i]->Release();
            CoTaskMemFree(devices);
        });
        if (!count) return false;
        activation = devices[0];
        ComPtr<IMFAttributes> attributes;
        completion.Attach(new Completion);
        return SUCCEEDED(activation->ActivateObject(IID_PPV_ARGS(encoder.GetAddressOf()))) &&
            SUCCEEDED(encoder->GetAttributes(attributes.GetAddressOf())) &&
            SUCCEEDED(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE)) &&
            SUCCEEDED(encoder.As(&events));
    }

    bool waitFor(MediaEventType wanted)
    {
        if (!events) return true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        while (wanted != METransformNeedInput || !inputs) {
            MediaEventType kind{};
            if (std::chrono::steady_clock::now() >= deadline ||
                !completion->next(events.Get(), deadline, kind)) return false;
            if (kind == METransformNeedInput) ++inputs;
            if (kind == METransformHaveOutput) return wanted == METransformHaveOutput;
        }
        --inputs;
        return true;
    }

    bool setType(bool compressed, int kbps)
    {
        ComPtr<IMFMediaType> type;
        const auto subtype = hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264;
        if (FAILED(mediaType(type.GetAddressOf())) ||
            FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
            FAILED(type->SetGUID(MF_MT_SUBTYPE, compressed ? subtype : MFVideoFormat_NV12)) ||
            FAILED(MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width, height)) ||
            FAILED(MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps, 1)) ||
            FAILED(MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) ||
            FAILED(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive))) return false;
        if (!compressed) return SUCCEEDED(encoder->SetInputType(0, type.Get(), 0));
        const UINT32 profile = hevc ? UINT32(eAVEncH265VProfile_Main_420_8)
                                    : UINT32(events ? eAVEncH264VProfile_Main : eAVEncH264VProfile_Base);
        return SUCCEEDED(type->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000)) &&
               SUCCEEDED(type->SetUINT32(MF_MT_MPEG2_PROFILE, profile)) &&
               SUCCEEDED(encoder->SetOutputType(0, type.Get(), 0));
    }
};

MfEncoder::MfEncoder() = default;
MfEncoder::~MfEncoder() = default;

bool MfEncoder::open(QSize size, int fps, int kbps, bool hardware, int bufferBytes, bool hevc)
{
    d = std::make_unique<Impl>();
    if (hevc && !hardware) return false;
    d->hevc = hevc;
    if (size.isEmpty() || fps < 1 || fps > 240 || kbps < 128 || kbps > 100000) return false;
    if (!d->startup || !d->shutdown || !d->sample || !d->buffer || !d->mediaType) return false;
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    d->com = SUCCEEDED(hr);
    if ((!d->com && hr != RPC_E_CHANGED_MODE) || FAILED(d->startup(MF_VERSION, MFSTARTUP_LITE)))
        return false;
    d->started = true;
    if (hardware) {
        if (!d->openHardware()) return false;
    } else if (FAILED(CoCreateInstance(__uuidof(CMSH264EncoderMFT), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(d->encoder.GetAddressOf())))) return false;
    auto &api = d->api;
    if (FAILED(d->encoder->QueryInterface(IID_ICodecAPI, reinterpret_cast<void **>(api.GetAddressOf()))))
        return false;
    VARIANT lowLatency{};
    lowLatency.vt = VT_BOOL;
    lowLatency.boolVal = VARIANT_TRUE;
    const GUID lowLatencyMode{STATIC_CODECAPI_AVLowLatencyMode};
    if (FAILED(api->SetValue(&lowLatencyMode, &lowLatency)) && !hardware) return false;
    const auto option = [&](GUID key, ULONG n) {
        VARIANT v{};
        v.vt = VT_UI4;
        v.ulVal = n;
        return api->SetValue(&key, &v) == S_OK; // Optional tuning varies by Windows version.
    };
    if (hardware) option({STATIC_CODECAPI_AVScenarioInfo}, eAVScenarioInfo_DisplayRemoting);
    const bool cbr = option({STATIC_CODECAPI_AVEncCommonRateControlMode}, eAVEncCommonRateControlMode_CBR);
    if (!hardware) option({STATIC_CODECAPI_AVEncCommonQualityVsSpeed}, 10);
    // Leave the Microsoft software encoder's buffer alone. It can accept a
    // small HRD but overshoot the rate badly after a live downshift.
    if (hardware) {
        option({STATIC_CODECAPI_AVEncCommonMeanBitRate}, kbps * 1000);
        const bool hrd = option({STATIC_CODECAPI_AVEncCommonBufferSize},
                                bufferBytes > 0 ? bufferBytes : kbps * 250);
        d->refinement = cbr && hrd && bufferBytes > 0;
    }
    option({STATIC_CODECAPI_AVEncMPVDefaultBPictureCount}, 0);
    if (!option({STATIC_CODECAPI_AVEncMPVGOPSize}, 2 * fps)) d->refinement = false;
    if (!hardware) option({STATIC_CODECAPI_AVEncNumWorkerThreads}, std::clamp(QThread::idealThreadCount() / 2, 1, 6));
    d->width = size.width();
    d->height = size.height();
    d->fps = fps;
    MFT_OUTPUT_STREAM_INFO info{};
    const bool success = d->setType(true, kbps) && d->setType(false, kbps) &&
        SUCCEEDED(d->encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
        SUCCEEDED(d->encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0)) &&
        SUCCEEDED(d->encoder->GetOutputStreamInfo(0, &info));
    if (!success) return false;
    d->ready = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) ||
        (info.cbSize && info.cbSize <= 16 * 1024 * 1024 &&
         SUCCEEDED(d->buffer(info.cbSize, d->output.GetAddressOf())));
    // With a 32-byte pitch multiple, packed NV12 has the same visible row
    // layout as the normal swscale destination. In-place transforms cannot
    // share an immutable input across multiple submissions.
    MFT_INPUT_STREAM_INFO input{};
    if (d->ready && d->aligned && !(d->width % 32) && !(d->height % 2) &&
        qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_MF_DIRECT") != 1 &&
        SUCCEEDED(d->encoder->GetInputStreamInfo(0, &input)) &&
        !(input.dwFlags & MFT_INPUT_STREAM_PROCESSES_IN_PLACE) &&
        input.cbSize <= DWORD(d->width * d->height * 3 / 2) && input.cbAlignment <= 4096)
        d->alignmentMask = std::bit_ceil(std::max<DWORD>(32, input.cbAlignment)) - 1;
    return d->ready;
}

bool MfEncoder::supportsRefinement() const
{
    return d && d->ready && d->refinement;
}

MfEncoder::RateChange MfEncoder::setRate(int kbps, int fps, int bufferBytes)
{
    if (!d || !d->index || fps < 1 || fps > 240 || kbps < 128 || kbps > 100000) return RateChange::Rejected;
    // Capture controls cadence. The MFT still timestamps samples at its
    // original rate, so preserve the requested bits per submitted frame.
    if (fps * 2 < d->fps || fps > d->fps * 2) return RateChange::Rejected;
    const int nominalKbps = (kbps * d->fps + fps / 2) / fps;
    if (nominalKbps < 128 || nominalKbps > 100000) return RateChange::Rejected;
    // The Microsoft software MFT can return E_NOTIMPL for IsModifiable
    // even when it accepts live bitrate changes. Verify the actual property.
    const GUID key{STATIC_CODECAPI_AVEncCommonMeanBitRate};
    if (d->api->IsSupported(&key) != S_OK) return RateChange::Rejected;
    const ULONG bps = ULONG(nominalKbps) * 1000;
    VARIANT requested{};
    requested.vt = VT_UI4;
    requested.ulVal = bps;
    if (FAILED(d->api->SetValue(&key, &requested))) return RateChange::Rejected;
    // AVEncCommonMeanBitRate returns a scalar VT_UI4 with no owned storage.
    VARIANT actual{};
    if (d->api->GetValue(&key, &actual) != S_OK || actual.vt != VT_UI4 || actual.ulVal != bps)
        return RateChange::Unverified;
    // A bitrate change alone may leave the old (larger) buffer in place.
    if (bufferBytes > 0) {
        const GUID bufferSize{STATIC_CODECAPI_AVEncCommonBufferSize};
        requested.ulVal = bufferBytes;
        d->api->SetValue(&bufferSize, &requested);
    }
    return RateChange::Applied;
}

bool MfEncoder::writeDirect(const std::function<bool(uchar *, int)> &writer)
{
    if (!d || !d->alignmentMask) return false;
    // Even after HaveOutput, the transform may retain the previous sample.
    // Allocate a fresh buffer, keeping the last successful picture only for
    // re-submission with a new timestamp. Never lock it again for writing.
    d->direct.Reset();
    const DWORD size = d->width * d->height * 3 / 2;
    const DWORD capacity = size + 64; // tail padding for SIMD, not part of the sample
    ComPtr<IMFMediaBuffer> buffer;
    BYTE *data = nullptr;
    if (SUCCEEDED(d->aligned(capacity, d->alignmentMask, buffer.GetAddressOf())) &&
        SUCCEEDED(buffer->Lock(&data, nullptr, nullptr))) {
        const bool ok = data && !(quintptr(data) & d->alignmentMask) && writer(data, int(capacity));
        if (SUCCEEDED(buffer->Unlock()) && ok && SUCCEEDED(buffer->SetCurrentLength(size))) {
            d->direct = std::move(buffer);
            return true;
        }
    }
    // Fall back before consuming an input request or advancing the timeline.
    d->alignmentMask = 0;
    return false;
}

QByteArray MfEncoder::encodeDirect()
{
    if (!d || !d->direct || !d->waitFor(METransformNeedInput)) return {};
    return d->submit(d->direct.Get());
}

QByteArray MfEncoder::encode(const uchar *y, int yStride, const uchar *uv, int uvStride)
{
    // The MFT may retain an input sample. Copy the two NV12 planes into its
    // own contiguous buffer, excluding any padding added by swscale.
    if (!d || !d->ready || !y || !uv || yStride < d->width || uvStride < d->width ||
        !d->waitFor(METransformNeedInput)) return {};
    ComPtr<IMFMediaBuffer> buffer;
    const DWORD size = d->width * d->height * 3 / 2;
    BYTE *dst = nullptr;
    if (FAILED(d->buffer(size, buffer.GetAddressOf())) || FAILED(buffer->Lock(&dst, nullptr, nullptr)))
        return {};
    for (int i = 0; i < d->height; ++i)
        std::memcpy(dst + i * d->width, y + i * yStride, d->width);
    dst += d->height * d->width;
    for (int i = 0; i < d->height / 2; ++i)
        std::memcpy(dst + i * d->width, uv + i * uvStride, d->width);
    if (FAILED(buffer->Unlock()) || FAILED(buffer->SetCurrentLength(size))) return {};
    return d->submit(buffer.Get());
}

QByteArray MfEncoder::Impl::submit(IMFMediaBuffer *picture)
{
    ComPtr<IMFSample> input, resultSample;
    if (FAILED(sample(input.GetAddressOf()))) return {};
    const auto time = index * 10000000 / fps;
    const auto next = ++index * 10000000 / fps;
    if (FAILED(input->AddBuffer(picture)) || FAILED(input->SetSampleTime(time)) ||
        FAILED(input->SetSampleDuration(next - time)) ||
        FAILED(encoder->ProcessInput(0, input.Get(), 0)) || !waitFor(METransformHaveOutput)) return {};
    if (output && (FAILED(sample(resultSample.GetAddressOf())) || FAILED(output->SetCurrentLength(0)) ||
                   FAILED(resultSample->AddBuffer(output.Get())))) return {};
    MFT_OUTPUT_DATA_BUFFER result{};
    result.pSample = resultSample.Get();
    DWORD status = 0;
    const auto hr = encoder->ProcessOutput(0, 1, &result, &status);
    if (!output) resultSample.Attach(result.pSample);
    if (result.pEvents) result.pEvents->Release();
    if (FAILED(hr) || !resultSample || (result.dwStatus & MFT_OUTPUT_DATA_BUFFER_INCOMPLETE)) return {};
    ComPtr<IMFMediaBuffer> compressed;
    BYTE *dst = nullptr;
    DWORD bytes = 0;
    if (FAILED(resultSample->ConvertToContiguousBuffer(compressed.GetAddressOf())) ||
        FAILED(compressed->Lock(&dst, nullptr, &bytes))) return {};
    const auto unlock = qScopeGuard([&] { compressed->Unlock(); });
    if (!bytes || bytes > wire::MaxJpeg) return {};
    return QByteArray(reinterpret_cast<const char *>(dst), bytes);
}
}
