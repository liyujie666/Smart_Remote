// Standalone MinGW C++20 probe. Use Compare.ps1's Qt + FFmpeg include/library
// paths and -lswscale -lavutil -lQt6Gui -lQt6Core -ld3d11 -ldxgi -ldxguid.
// No desktop access. Compare the same synthetic BGRA texture through both
// readback paths, keeping device setup and NV12 verification out of timings.
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <QElapsedTimer>
#include <QImage>
#include <QScopeGuard>
#include <QThread>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
extern "C" {
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

using Microsoft::WRL::ComPtr;

static void check(bool ok, const char *what)
{
    if (ok) return;
    std::fprintf(stderr, "%s failed\n", what);
    std::exit(1);
}

static void measure(ID3D11Device *device, ID3D11DeviceContext *context,
                    int w, int h, int outW, int outH)
{
    QImage packed(w, h, QImage::Format_RGB32);
    check(!packed.isNull() && packed.bytesPerLine() == w * 4, "packed buffer");
    for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgb *>(packed.scanLine(y));
        for (int x = 0; x < w; ++x)
            row[x] = qRgb((x ^ y) + y, 7 * y + x, 3 * x - y);
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_DEFAULT;
    D3D11_SUBRESOURCE_DATA initial{packed.constBits(), UINT(w * 4), 0};
    ComPtr<ID3D11Texture2D> texture, staging;
    check(SUCCEEDED(device->CreateTexture2D(&desc, &initial, &texture)), "texture");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "staging");
    packed.fill(Qt::black);
    auto *pixels = packed.bits();

    auto *scale = sws_alloc_context();
    auto *source = av_frame_alloc();
    AVFrame *targets[] = {av_frame_alloc(), av_frame_alloc()};
    check(scale && source && targets[0] && targets[1], "converter allocation");
    const auto release = qScopeGuard([&] {
        sws_freeContext(scale);
        av_frame_free(&source);
        for (auto &target : targets) av_frame_free(&target);
    });
    for (auto *target : targets) {
        target->width = outW;
        target->height = outH;
        target->format = AV_PIX_FMT_NV12;
        check(av_frame_get_buffer(target, 32) >= 0, "NV12 buffer");
    }
    auto option = [&](const char *name, int value) {
        check(av_opt_set_int(scale, name, value, 0) >= 0, name);
    };
    option("srcw", w);
    option("srch", h);
    option("src_format", AV_PIX_FMT_BGRA);
    option("dstw", outW);
    option("dsth", outH);
    option("dst_format", AV_PIX_FMT_NV12);
    option("sws_flags", w == outW ? SWS_FAST_BILINEAR : SWS_LANCZOS);
    option("threads", std::clamp(QThread::idealThreadCount(), 1, 4));
    check(sws_init_context(scale, nullptr, nullptr) >= 0, "swscale setup");

    // Alternate which path runs first in each pair, including warm-up.
    for (int i = -10; i < 100; ++i) {
        for (int pass = 0; pass < 2; ++pass) {
            const bool direct = (i + pass) % 2 != 0;
            D3D11_MAPPED_SUBRESOURCE map{};
            QElapsedTimer timer;
            timer.start();
            context->CopyResource(staging.Get(), texture.Get());
            check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))
                  && map.pData && map.RowPitch >= UINT(w * 4), "map");
            const auto mapped = timer.nsecsElapsed();
            const auto *data = static_cast<const uchar *>(map.pData);
            if (!direct) {
                for (int y = 0; y < h; ++y)
                    std::memcpy(pixels + y * w * 4, data + size_t(y) * map.RowPitch, w * 4);
                context->Unmap(staging.Get(), 0);
            }
            const QImage image(direct ? data : pixels, w, h, direct ? map.RowPitch : w * 4,
                               QImage::Format_RGB32);
            check(!image.isNull(), "image");
            const auto ready = timer.nsecsElapsed();
            source->width = w;
            source->height = h;
            source->format = AV_PIX_FMT_BGRA;
            source->linesize[0] = int(image.bytesPerLine());
            source->data[0] = const_cast<uint8_t *>(image.constBits());
            source->buf[0] = av_buffer_create(source->data[0], image.sizeInBytes(),
                [](void *, uint8_t *) {}, nullptr, AV_BUFFER_FLAG_READONLY);
            check(source->buf[0] && sws_scale_frame(scale, targets[direct], source) >= 0, "convert");
            av_frame_unref(source);
            if (direct) context->Unmap(staging.Get(), 0);
            const auto done = timer.nsecsElapsed();
            if (i >= 0)
                std::printf("%d,%d,%d,%d,%u,%d,%s,%.3f,%.3f,%.3f,%.3f\n",
                    w, h, outW, outH, map.RowPitch, i, direct ? "mapped" : "packed",
                    mapped / 1e3, (ready - mapped) / 1e3, (done - ready) / 1e3, done / 1e3);
        }
        for (int plane = 0; plane < 2; ++plane) {
            for (int y = 0; y < (outH >> plane); ++y)
                check(!std::memcmp(targets[0]->data[plane] + y * targets[0]->linesize[plane],
                                   targets[1]->data[plane] + y * targets[1]->linesize[plane], outW),
                      "NV12 equality");
        }
    }
}

int main()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
        &context)), "D3D11 hardware device");
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    check(SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
          SUCCEEDED(adapter->GetDesc(&desc)), "adapter");
    std::fprintf(stderr, "adapter=%04x:%04x swscale=%u\n",
                 desc.VendorId, desc.DeviceId, swscale_version());
    std::puts("width,height,out_w,out_h,pitch,pair,path,map_us,prepare_us,convert_us,total_us");
    measure(device.Get(), context.Get(), 1366, 768, 1366, 768);
    measure(device.Get(), context.Get(), 1920, 1080, 1920, 1080);
    measure(device.Get(), context.Get(), 2560, 1440, 2560, 1440);
    measure(device.Get(), context.Get(), 3840, 2160, 1920, 1080);
    std::fprintf(stderr, "NV12 equality passed for all pairs\n");
}
