#include "gpuvideo.h"
#include <QLoggingCategory>
#include <QScopeGuard>
#include <array>
#include <bit>
#include <d3dcompiler.h>
#include <d3d11.h>
#include <wrl/client.h>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

namespace codec {
namespace {
using Microsoft::WRL::ComPtr;
Q_LOGGING_CATEGORY(gpuLog, "smartremote.video", QtInfoMsg)

// Each slot has one writer (FFmpeg device) and one reader (Qt device).
// Key 0 always means idle. The shared_ptr lease covers the interval between
// publishing the frame and the last repaint, including dropped GUI updates.
// With a single key, dropping an unpainted frame needs no GPU work.
struct Surface final : GpuSurface {
    QSize visible;
    HANDLE handle = nullptr; // Legacy DXGI handle, owned by the texture.
    ComPtr<ID3D11Texture2D> output, input;
    ComPtr<IDXGIKeyedMutex> writer, reader;
    ComPtr<ID3D11UnorderedAccessView> view;

    QSize size() const override { return visible; }

    bool create(ID3D11Device *device, QSize size)
    {
        visible = size;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = size.width();
        desc.Height = size.height();
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        ComPtr<IDXGIResource> resource;
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &output))
            && SUCCEEDED(output.As(&writer)) && SUCCEEDED(output.As(&resource))
            && SUCCEEDED(resource->GetSharedHandle(&handle))
            && SUCCEEDED(device->CreateUnorderedAccessView(output.Get(), nullptr, &view));
    }

    // Only called on the Qt render thread. The copy leaves Qt sampling its
    // own texture, without holding a cross-device lock during rendering.
    Result copyTo(ID3D11Texture2D *target) override
    {
        ComPtr<ID3D11Device> device, previous;
        target->GetDevice(&device);
        if (input) input->GetDevice(&previous);
        if (previous.Get() != device.Get()) {
            reader.Reset();
            input.Reset();
            if (FAILED(device->OpenSharedResource(handle, IID_PPV_ARGS(&input)))
                || FAILED(input.As(&reader))) return Result::Failed;
        }
        ComPtr<ID3D11DeviceContext> ctx;
        device->GetImmediateContext(&ctx);
        // WAIT_TIMEOUT and WAIT_ABANDONED are positive, not failed HRESULTs.
        if (!reader) return Result::Failed;
        const auto lock = reader->AcquireSync(0, 5);
        if (lock == WAIT_TIMEOUT) return Result::Busy;
        if (lock != S_OK) return Result::Failed;
        ctx->CopyResource(target, input.Get());
        return reader->ReleaseSync(0) == S_OK && SUCCEEDED(device->GetDeviceRemovedReason())
            ? Result::Copied : Result::Failed;
    }
};

// Compile only once, on first use. Unsupported runtimes retain the CPU path.
// Process a 2x2 NV12 block per thread without applying driver enhancements.
QByteArray shaderCode()
{
    static constexpr char source[] = R"(
        Texture2D<float> luma : register(t0);
        Texture2D<float2> chroma : register(t1);
        RWTexture2D<float4> rgba : register(u0);
        // Approximate the bundled x86 swscale fast bilinear sampling.
        // At 32-aligned widths its 7-bit phase restarts in each eighth
        // of the visible line. The unaligned path blends the left tap.
        uint nextX(uint x, uint width, uint span) {
            return span ? min(width - 1, x + 1) : max(1u, x) - 1;
        }
        int2 mixSamples(int2 a, int2 b, uint x, uint span) {
            if (span) {
                int phase = 1 + (((x % span) * 20) >> 9);
                return a * 128 + (b - a) * phase;
            }
            int weight = x < 7 ? 0 : int(20 * x + 12);
            return a * 128 + (((b - a) * weight) >> 9);
        }
        int2 readUV(uint2 p, uint width, uint span) {
            int2 a = int2(round(chroma[p] * 255));
            int2 b = int2(round(chroma[uint2(nextX(p.x, width, span), p.y)] * 255));
            return mixSamples(a, b, p.x, span) - 128 * 128;
        }
        [numthreads(8, 8, 1)]
        void main(uint3 pos : SV_DispatchThreadID) {
            uint w, h;
            chroma.GetDimensions(w, h);
            if (pos.x >= w || pos.y >= h) return;
            uint span = (w % 16 == 0) ? w / 4 : 0;
            int2 uv = readUV(pos.xy, w, span);
            int2 prev = readUV(uint2(pos.x, max(1u, pos.y) - 1), w, span);
            [unroll] for (uint i = 0; i < 4; ++i) {
                uint2 pixel = 2 * pos.xy + uint2(i & 1, i >> 1);
                int2 c = (i < 2 || pos.y == h - 1) ? ((uv + prev) >> 5) : (uv >> 4);
                // Limited-range BT.601, truncate each signed contribution
                // separately just like the CPU path. The UAV clamps RGB.
                int3 rgb = int3((c.y * 13075) >> 16,
                    ((c.x * -3209) >> 16) + ((c.y * -6660) >> 16),
                    (c.x * 16525) >> 16);
                int a = int(round(luma[pixel] * 255));
                int b = int(round(luma[uint2(nextX(pixel.x, 2 * w, span), pixel.y)] * 255));
                int y = (mixSamples(a, b, pixel.x, span).x >> 4) - 128;
                rgb += (y * 9539) >> 16;
                rgba[pixel] = float4(float3(rgb) / 255.0, 1.0);
            }
        }
    )";
    auto module = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return {};
    const auto unload = qScopeGuard([module] { FreeLibrary(module); });
    auto compile = std::bit_cast<decltype(&D3DCompile)>(GetProcAddress(module, "D3DCompile"));
    ComPtr<ID3DBlob> bytecode;
    if (!compile || FAILED(compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "main",
                                   "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytecode, nullptr)))
        return {};
    return QByteArray(static_cast<const char *>(bytecode->GetBufferPointer()), bytecode->GetBufferSize());
}
}

struct GpuConverter::Impl {
    ID3D11Device *device = nullptr;
    QSize visible;
    ComPtr<ID3D11Texture2D> nv12;
    ComPtr<ID3D11ShaderResourceView> y, uv;
    ComPtr<ID3D11ComputeShader> shader;
    std::array<std::shared_ptr<Surface>, Capacity> pool;
    int timeouts = 0;
    bool failed = false;

    bool open()
    {
        static const QByteArray code = shaderCode();
        if (code.isEmpty() || FAILED(device->CreateComputeShader(code.constData(), code.size(),
                                                                 nullptr, &shader))) return false;
        // Decoder texture arrays cannot generally be bound as shader inputs.
        // Copy only the current visible slice, dropping any coded padding.
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = visible.width();
        desc.Height = visible.height();
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &nv12))) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view.Texture2D.MipLevels = 1;
        view.Format = DXGI_FORMAT_R8_UNORM;
        if (FAILED(device->CreateShaderResourceView(nv12.Get(), &view, &y))) return false;
        view.Format = DXGI_FORMAT_R8G8_UNORM;
        return SUCCEEDED(device->CreateShaderResourceView(nv12.Get(), &view, &uv));
    }

    bool blit(AVD3D11VADeviceContext *d, const AVFrame *frame, Surface &surface)
    {
        if (!shader && !open()) return false;
        if (!surface.output && !surface.create(device, visible)) return false;
        auto *texture = reinterpret_cast<ID3D11Texture2D *>(frame->data[0]);
        const UINT slice = UINT(reinterpret_cast<uintptr_t>(frame->data[1]));
        const D3D11_BOX rect{0, 0, 0, UINT(visible.width()), UINT(visible.height()), 1};
        const auto lock = surface.writer->AcquireSync(0, 5);
        if (lock == WAIT_TIMEOUT && ++timeouts < 3) return false;
        timeouts = 0;
        if (lock != S_OK) return false;
        auto *ctx = d->device_context;
        ctx->CopySubresourceRegion(nv12.Get(), 0, 0, 0, 0, texture, slice, &rect);
        ID3D11ShaderResourceView *planes[]{y.Get(), uv.Get()};
        ctx->CSSetShaderResources(0, 2, planes);
        ctx->CSSetUnorderedAccessViews(0, 1, surface.view.GetAddressOf(), nullptr);
        ctx->CSSetShader(shader.Get(), nullptr, 0);
        ctx->Dispatch((rect.right + 15) / 16, (rect.bottom + 15) / 16, 1);
        ID3D11UnorderedAccessView *empty = nullptr;
        ctx->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
        planes[0] = planes[1] = nullptr;
        ctx->CSSetShaderResources(0, 2, planes);
        ctx->CSSetShader(nullptr, nullptr, 0);
        return surface.writer->ReleaseSync(0) == S_OK && SUCCEEDED(device->GetDeviceRemovedReason());
    }
};

GpuConverter::GpuConverter() = default;
GpuConverter::~GpuConverter() = default;
void GpuConverter::reset() { d.reset(); }

std::shared_ptr<GpuSurface> GpuConverter::convert(const AVFrame *frame)
{
    if (!frame->hw_frames_ctx || !frame->data[0] || ((frame->width | frame->height) & 1)
        || (frame->flags & AV_FRAME_FLAG_INTERLACED) || frame->color_range == AVCOL_RANGE_JPEG
        || (frame->colorspace != AVCOL_SPC_UNSPECIFIED && frame->colorspace != AVCOL_SPC_BT470BG
            && frame->colorspace != AVCOL_SPC_SMPTE170M))
        return {};
    auto *hw = reinterpret_cast<AVHWFramesContext *>(frame->hw_frames_ctx->data);
    if (hw->sw_format != AV_PIX_FMT_NV12) return {};
    auto *ctx = static_cast<AVD3D11VADeviceContext *>(hw->device_ctx->hwctx);
    if (ctx->device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return {};
    const QSize size(frame->width, frame->height);
    if (!d || d->device != ctx->device || size != d->visible) {
        d = std::make_unique<Impl>();
        d->device = ctx->device;
        d->visible = size;
    }
    if (d->failed) return {};
    for (auto &slot : d->pool) {
        if (!slot) slot = std::make_shared<Surface>();
        if (slot.use_count() != 1) continue;
        ctx->lock(ctx->lock_ctx);
        const auto unlock = qScopeGuard([ctx] { ctx->unlock(ctx->lock_ctx); });
        if (d->blit(ctx, frame, *slot)) return slot;
        if (d->timeouts) return {};
        d->failed = true;
        qCWarning(gpuLog) << "D3D11 video processing unavailable, downloading frames" << size;
        break;
    }
    // Back pressure or incompatible driver: use the already decoded frame.
    return {};
}
}
