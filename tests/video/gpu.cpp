// gpu_bench generate input.bin
// gpu_bench replay input.bin output-directory [rounds]
// gpu_bench pipeline [rounds]   (paced local capture -> MF -> D3D11 -> Qt)
// A real Qt Quick D3D11 scene graph with a private render target, no swapchain
// and no desktop capture. Generate once, then feed identical packets to both builds.
#include "desktopview.h"
#include "document.h"
#include "video.h"
#ifndef SR_GPU_BASELINE
#include "gpuvideo.h"
#include <future>
#endif
#include <QDataStream>
#include <QDir>
#include <QGuiApplication>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSaveFile>
#include <QScopeGuard>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <vector>
#include <d3d11.h>
#include <wrl/client.h>

namespace {
using Microsoft::WRL::ComPtr;
constexpr int Warm = 12, Frames = 180;
constexpr quint32 Magic = 0x53524731; // SRG1
constexpr Qt::GlobalColor Colors[] = {Qt::white, Qt::red, Qt::green, Qt::blue,
                                      Qt::yellow, Qt::cyan, Qt::magenta, Qt::black};

void check(bool ok, const char *message)
{
    if (!ok) throw std::runtime_error(message);
}

double cpuMs()
{
    FILETIME start, end, kernel, user;
    check(GetProcessTimes(GetCurrentProcess(), &start, &end, &kernel, &user), "GetProcessTimes");
    const auto ticks = [](FILETIME v) { return (quint64(v.dwHighDateTime) << 32) | v.dwLowDateTime; };
    return (ticks(kernel) + ticks(user)) / 10000.0;
}

struct Timing {
    std::vector<double> encode, decode, render, completed;
    QElapsedTimer wall;
    double startCpu = 0;

    void start()
    {
        encode.reserve(Frames);
        decode.reserve(Frames);
        render.reserve(Frames);
        completed.reserve(Frames);
        startCpu = cpuMs();
        wall.start();
    }
    double ms() const { return wall.nsecsElapsed() / 1e6; }
    void report(const char *mode, int height, int round, double drain = 0, double budget = 0)
    {
        const double elapsed = ms(), cpu = cpuMs() - startCpu;
        std::printf("%s,%d,%d,%d", mode, height, round, Frames);
        for (auto *v : {&encode, &decode, &render, &completed}) {
            if (v->empty()) { std::printf(",,"); continue; }
            std::sort(v->begin(), v->end());
            std::printf(",%.4f,%.4f", std::accumulate(v->begin(), v->end(), 0.0) / Frames,
                        v->at((Frames * 95 - 1) / 100));
        }
        std::printf(",%.4f,%.2f,%.4f", cpu / Frames, 1000 * Frames / elapsed, drain);
        if (!completed.empty()) {
            std::printf(",%.4f,%.4f", completed[(Frames * 99 - 1) / 100], completed.back());
            if (budget) std::printf(",%d", int(completed.end() -
                std::upper_bound(completed.begin(), completed.end(), budget)));
            else std::printf(",");
        } else std::printf(",,,");
        std::puts("");
        std::fflush(stdout);
    }
};

// Each independent clip starts with an IDR. Only the contiguous scroll after
// warmup is timed. The final still, refinements and color bars test correctness.
using Clip = QList<QByteArray>;
Clip generate(const QImage &doc, int height)
{
    codec::VideoEncoder encoder;
    const codec::VideoSettings settings{height, height == 1080 ? 60 : 30, height == 1080 ? 12000 : 3000};
    Clip clip;
    clip.reserve(Warm + Frames + 5);
    auto append = [&](QByteArray packet) {
        check(!packet.isEmpty() && encoder.backend() == QStringLiteral("H.264 · MF 硬编"), "MF hardware required");
        clip.append(std::move(packet));
    };
    Timing t;
    for (int i = 0; i < Warm + Frames; ++i) {
        const int top = i * 270 / settings.fps;
        const QImage page(doc.constScanLine(top), 1920, 1080, doc.bytesPerLine(), doc.format());
        if (i == Warm) t.start();
        const double start = i < Warm ? 0 : t.ms();
        auto packet = encoder.encode(page, settings);
        if (i >= Warm) t.encode.push_back(t.ms() - start);
        append(std::move(packet));
    }
    t.report("mf", height, 0);
    encoder.reset();
    append(encoder.encode(doc.copy(0, 23, 1920, 1080), settings));
    for (int i = 0; i < 3; ++i) {
        auto packet = encoder.refine(settings);
        if (packet.isEmpty()) break;
        append(std::move(packet));
    }
    check(clip.size() > Warm + Frames + 1, "MF still refinement required");
    QImage bars(1920, 1080, QImage::Format_RGB32);
    QPainter p(&bars);
    for (int i = 0; i < 8; ++i) p.fillRect(i * 240, 0, 240, 1080, Colors[i]);
    p.end();
    encoder.reset();
    append(encoder.encode(bars, settings));
    return clip;
}

struct Scene {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> target;
    ComPtr<ID3D11Texture2D> pixel;
    ComPtr<ID3D11Query> fence;
    QQuickRenderControl control;
    QQuickWindow window{&control};
    DesktopView view{window.contentItem()};
    const QSize size;
#ifdef SR_GPU_BASELINE
    const bool gpu = false;
    const char *mode = "baseline";
#else
    const bool gpu = qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_GPU_DISPLAY") != 1;
    const char *mode = gpu ? "gpu" : "fallback";
#endif

    explicit Scene(int h, int w = 0) : size(w ? w : h * 16 / 9, h)
    {
        window.setColor(Qt::black);
        window.setGeometry(QRect(QPoint(), size));
        window.contentItem()->setSize(size);
        view.setSize(size);
        check(control.initialize(), "QQuickRenderControl initialization");
        auto *r = window.rendererInterface();
        check(r->graphicsApi() == QSGRendererInterface::Direct3D11, "D3D11 scene graph required");
        device = static_cast<ID3D11Device *>(r->getResource(&window, QSGRendererInterface::DeviceResource));
        check(device.Get(), "Qt D3D11 device");
        device->GetImmediateContext(context.GetAddressOf());
        D3D11_TEXTURE2D_DESC d{};
        d.Width = size.width();
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        check(SUCCEEDED(device->CreateTexture2D(&d, nullptr, &target)), "create render target");
        d.Width = d.Height = 1;
        d.BindFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(SUCCEEDED(device->CreateTexture2D(&d, nullptr, &pixel)), "pixel staging");
        D3D11_QUERY_DESC q{D3D11_QUERY_EVENT, 0};
        check(SUCCEEDED(device->CreateQuery(&q, &fence)), "create GPU event");
        window.setRenderTarget(QQuickRenderTarget::fromD3D11Texture(target.Get(), d.Format, size));
        QImage seed(size, QImage::Format_RGB32);
        seed.fill(Qt::black);
        view.present(seed);
        draw();
        QCoreApplication::processEvents();
    }
    ~Scene() { control.invalidate(); }

    void draw(bool requireGpu = true)
    {
        control.polishItems();
        control.beginFrame();
        control.sync();
        control.render();
        control.endFrame();
#ifndef SR_GPU_BASELINE
        check(!requireGpu || !gpu || view.gpuDevice(), "D3D11 GPU display unavailable or lost");
#endif
    }
    void drain()
    {
        context->End(fence.Get());
        context->Flush();
        QElapsedTimer wait;
        wait.start();
        HRESULT result;
        while ((result = context->GetData(fence.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE) {
            check(wait.elapsed() < 5000, "GPU timeout");
            SwitchToThread();
        }
        check(result == S_OK, "GPU event failed");
    }
    // The timed pipeline waits on the same final pixel in both builds.
    // Avoid charging a busy polling loop as application CPU time.
    void waitForPixel()
    {
        const D3D11_BOX box{0, 0, 0, 1, 1, 1};
        context->CopySubresourceRegion(pixel.Get(), 0, 0, 0, 0, target.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE data{};
        check(SUCCEEDED(context->Map(pixel.Get(), 0, D3D11_MAP_READ, 0, &data)), "pixel wait");
        context->Unmap(pixel.Get(), 0);
    }
    QImage readback()
    {
        D3D11_TEXTURE2D_DESC d;
        target->GetDesc(&d);
        d.BindFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> stage;
        check(SUCCEEDED(device->CreateTexture2D(&d, nullptr, &stage)), "create readback buffer");
        context->CopyResource(stage.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE data{};
        check(SUCCEEDED(context->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &data)), "readback map");
        const auto image = QImage(static_cast<const uchar *>(data.pData), size.width(), size.height(),
                                  data.RowPitch, QImage::Format_RGBA8888).copy();
        context->Unmap(stage.Get(), 0);
        return image;
    }

    void replay(codec::VideoDecoder &decoder, const Clip &clip, int round, const QDir &out)
    {
        Timing t;
        const bool sync = qEnvironmentVariableIntValue("SR_BENCH_GPU_SYNC") == 1;
        for (int i = 0; i < clip.size(); ++i) {
            if (i == Warm) { drain(); t.start(); }
            const bool timed = i >= Warm && i < Warm + Frames;
            const double start = timed ? t.ms() : 0;
#ifdef SR_GPU_BASELINE
            auto image = decoder.decode(clip[i], true);
#else
            auto image = decoder.decodeForDisplay(clip[i], view.gpuDevice());
#endif
            const double decoded = timed ? t.ms() : 0;
            check(!image.isNull(), "failed to decode packet");
#ifdef SR_GPU_BASELINE
            view.present(image);
#else
            view.presentFrame(image);
#endif
            draw();
            if (timed) {
                t.decode.push_back(decoded - start);
                t.render.push_back(t.ms() - decoded);
                if (sync) {
                    waitForPixel();
                    t.completed.push_back(t.ms() - start);
                }
            }
            check(view.frameSize() == size, "decoded size mismatch");
            check(decoder.backend().contains("GPU") == gpu && (gpu || decoder.backend().contains("D3D11")),
                  "unexpected decoder backend");
            if (i == Warm + Frames - 1) {
                const double end = t.ms();
                drain();
                t.report(mode, size.height(), round, t.ms() - end);
            }
            if (round != 1) continue;
            const char *name = i == Warm + Frames - 1 ? "scroll" : i == Warm + Frames ? "still"
                             : i == clip.size() - 2 ? "refined" : i == clip.size() - 1 ? "bars" : nullptr;
            if (!name) continue;
            const auto pixels = readback();
            check(pixels.save(out.filePath(QString("%1-%2.png").arg(size.height()).arg(name))), "save PNG");
            if (i == clip.size() - 1) for (int j = 0; j < 8; ++j) {
                const auto c = pixels.pixelColor((2 * j + 1) * size.width() / 16, size.height() / 2);
                const QColor ref(Colors[j]);
                check(std::abs(c.red() - ref.red()) <= 35 && std::abs(c.green() - ref.green()) <= 35 &&
                      std::abs(c.blue() - ref.blue()) <= 35, "color bar mismatch");
            }
        }
        view.present({});
        draw();
        check(view.frameSize().isEmpty() && readback().pixelColor(10, 10) == QColor(Qt::black), "clear failed");
    }

    void pipeline(const QImage &doc, int round)
    {
        const int h = size.height();
        const codec::VideoSettings settings{h, h == 1080 ? 60 : 30, h == 1080 ? 12000 : 3000};
        const double period = 1000.0 / settings.fps;
        codec::VideoEncoder encoder;
        codec::VideoDecoder decoder;
        ComPtr<ID3D11Device> host;
        ComPtr<ID3D11DeviceContext> ctx;
        ComPtr<ID3D11Texture2D> source, staging;
        check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &host, nullptr, &ctx)), "capture device");
        D3D11_TEXTURE2D_DESC d{};
        d.Width = doc.width();
        d.Height = doc.height();
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        D3D11_SUBRESOURCE_DATA init{doc.constBits(), UINT(doc.bytesPerLine()), 0};
        check(SUCCEEDED(host->CreateTexture2D(&d, &init, &source)), "source texture");
        d.Height = 1080;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(SUCCEEDED(host->CreateTexture2D(&d, nullptr, &staging)), "capture staging");
        QImage packed(1920, 1080, QImage::Format_RGB32);
#ifdef SR_GPU_BASELINE
        constexpr bool copy = true;
#else
        const bool copy = qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_DXGI_DIRECT") == 1;
#endif
        HANDLE tick = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                             TIMER_MODIFY_STATE | SYNCHRONIZE);
        check(tick, "high resolution timer");
        const auto close = qScopeGuard([tick]{ CloseHandle(tick); });
        Timing t;
        for (int i = 0; i < Warm + Frames; ++i) {
            if (i == Warm) t.start();
            const bool timed = i >= Warm;
            const double start = timed ? t.ms() : 0;
            const UINT top = i * 270 / settings.fps;
            const D3D11_BOX box{0, top, 0, 1920, top + 1080, 1};
            ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, source.Get(), 0, &box);
            D3D11_MAPPED_SUBRESOURCE data{};
            check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &data)), "capture map");
            QImage page(static_cast<const uchar *>(data.pData), 1920, 1080, data.RowPitch, QImage::Format_RGB32);
            if (copy) {
                for (int y = 0; y < 1080; ++y)
                    std::memcpy(packed.scanLine(y), page.constScanLine(y), 1920 * 4);
                ctx->Unmap(staging.Get(), 0);
            }
            const auto packet = encoder.encode(copy ? packed : page, settings);
            if (!copy) ctx->Unmap(staging.Get(), 0);
            const double encoded = timed ? t.ms() : 0;
            check(!packet.isEmpty() && encoder.backend() == QStringLiteral("H.264 · MF 硬编"), "pipeline MF");
#ifdef SR_GPU_BASELINE
            auto image = decoder.decode(packet, true);
#else
            auto image = decoder.decodeForDisplay(packet, view.gpuDevice());
#endif
            const double decoded = timed ? t.ms() : 0;
            check(image.size() == size && decoder.backend().contains("D3D11") &&
                  decoder.backend().contains("GPU") == gpu, "pipeline D3D11");
#ifdef SR_GPU_BASELINE
            view.present(image);
#else
            view.presentFrame(image);
#endif
            draw();
            const double rendered = timed ? t.ms() : 0;
            waitForPixel();
            if (!timed) continue;
            t.completed.push_back(t.ms() - start);
            t.encode.push_back(encoded - start); // Includes simulated capture.
            t.decode.push_back(decoded - encoded);
            t.render.push_back(rendered - decoded);
            LARGE_INTEGER due{};
            due.QuadPart = -LONGLONG(((i - Warm + 1) * period - t.ms()) * 10000);
            if (due.QuadPart < 0) {
                check(SetWaitableTimer(tick, &due, 0, nullptr, nullptr, FALSE), "timer set");
                check(WaitForSingleObject(tick, 1000) == WAIT_OBJECT_0, "tick wait");
            }
        }
        t.report(mode, h, round, 0, period);
    }
};

#ifndef SR_GPU_BASELINE
struct FailedImport final : codec::GpuSurface {
    QSize visible;
    QSize size() const override { return visible; }
    Result copyTo(ID3D11Texture2D *) override { return Result::Failed; }
};

void verify(const QImage &doc)
{
    for (QSize size : {QSize(1920, 1080), QSize(1366, 768), QSize(1280, 720)}) {
        auto frame = std::async(std::launch::async, [&] {
            codec::VideoEncoder encoder;
            codec::VideoDecoder decoder;
            const auto next = [&](int i, bool gpu) {
                const auto bytes = encoder.encode(doc.copy(QRect(QPoint(0, 3 * i), size)));
                auto picture = decoder.decodeForDisplay(bytes, gpu);
                check(picture.size() == size && decoder.backend().contains("D3D11"), "worker decode");
                return picture;
            };
            const auto cold = next(0, false).image;
            check(!cold.isNull(), "cold scene graph");
            const auto snapshot = cold.copy();
            // Keep a GUI reference across readback cache retirement. A busy
            // shared pool must still allow a fresh CPU conversion afterwards.
            for (int i = 1; i <= 8; ++i)
                check(bool(next(i, true).surface), "sustained GPU conversion");
            auto first = next(9, true), second = next(10, true), third = next(11, true);
            check(first.surface && second.surface && third.surface, "GPU pool");
            check(!next(12, true).image.isNull(), "busy pool fallback");
            second = {};
            auto latest = next(13, true);
            check(bool(latest.surface), "slot reuse");
            decoder.reset();
            check(cold == snapshot, "retired CPU image lifetime");
            return latest;
        }).get();
        // Outlive the decoder, render twice on distinct Qt devices, exercise
        // resizing without another decoded frame and force an import error.
        const auto cpu = frame.toImage();
        check(cpu.size() == size, "same-frame download");
        for (int i = 0; i < 2; ++i) {
            Scene scene(size.height(), size.width());
            scene.view.presentFrame(frame);
            scene.draw();
            const auto rendered = scene.readback().convertToFormat(QImage::Format_RGB32);
            qint64 delta = 0;
            for (int y = 0; y < size.height(); ++y)
                for (int x = 0; x < size.width() * 4; ++x)
                    delta += std::abs(cpu.constScanLine(y)[x] - rendered.constScanLine(y)[x]);
            const double mae = double(delta) / (size.width() * size.height() * 3);
            std::fprintf(stderr, "%dx%d device %d RGB MAE %.5f\n", size.width(), size.height(), i, mae);
            check(mae < 0.1, "GPU color mismatch");
            // Centering with a one-pixel margin must not blend the entire
            // desktop with the next column or row.
            for (QSize extra : {QSize(1, 0), QSize(0, 1)}) {
                scene.view.setSize(size + extra);
                scene.draw();
                check(scene.readback().convertToFormat(QImage::Format_RGB32) == rendered,
                      "native image lost pixel alignment");
            }
            scene.view.setSize(size / 2);
            scene.draw();
            scene.view.setSize(size);
            scene.draw();
            check(scene.readback().convertToFormat(QImage::Format_RGB32) == rendered, "static redraw");
            auto bad = std::make_shared<FailedImport>();
            bad->visible = size;
            scene.view.presentFrame({{}, bad, frame.picture});
            scene.draw(false);
            check(!scene.view.gpuDevice() && scene.readback().convertToFormat(QImage::Format_RGB32) == cpu,
                  "same-frame fallback");
            scene.view.present({});
            scene.draw();
            check(!scene.view.toDesktop({1, 1}) && scene.readback().pixelColor(1, 1) == QColor(Qt::black),
                  "clear after failure");
        }
    }
}
#endif
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
    try {
        const auto args = app.arguments();
        check(QGuiApplication::platformName() == "windows", "use QT_QPA_PLATFORM=windows");
#ifndef SR_GPU_BASELINE
        if (args.size() == 2 && args[1] == "verify") {
            verify(scrollingDocument());
            return 0;
        }
#endif
        std::puts("mode,height,round,frames,encode_avg_ms,encode_p95_ms,decode_avg_ms,decode_p95_ms,"
                  "render_avg_ms,render_p95_ms,completed_avg_ms,completed_p95_ms,cpu_ms_per_frame,fps,"
                  "drain_ms,completed_p99_ms,max_ms,over_budget");
        if (args.size() == 3 && args[1] == "generate") {
            const auto doc = scrollingDocument();
            check(!doc.isNull(), "Consolas required");
            QSaveFile file(args[2]);
            check(file.open(QIODevice::WriteOnly), "open output");
            QDataStream stream(&file);
            stream << Magic;
            for (int h : {1080, 720}) {
                const auto clip = generate(doc, h);
                stream << quint32(clip.size());
                for (const auto &packet : clip) stream << packet;
            }
            check(stream.status() == QDataStream::Ok && file.commit(), "write input");
        } else if ((args.size() == 2 || args.size() == 3) && args[1] == "pipeline") {
            const int rounds = args.size() == 3 ? args[2].toInt() : 1;
            const auto doc = scrollingDocument();
            check(rounds > 0 && rounds <= 20 && !doc.isNull(), "rounds or document");
            for (int h : {1080, 720}) {
                Scene scene(h);
                for (int i = 1; i <= rounds; ++i) scene.pipeline(doc, i);
            }
        } else {
            check((args.size() == 4 || args.size() == 5) && args[1] == "replay",
                  "generate <file> | replay <file> <png-dir> [rounds]");
            const int rounds = args.size() == 5 ? args[4].toInt() : 3;
            check(rounds > 0 && rounds <= 20 && QDir().mkpath(args[3]), "rounds or output directory");
            QFile file(args[2]);
            check(file.open(QIODevice::ReadOnly) && file.size() <= 64 * 1024 * 1024, "open input");
            QDataStream stream(&file);
            quint32 tag;
            stream >> tag;
            check(tag == Magic, "bad input version");
            codec::VideoDecoder decoder;
            for (int h : {1080, 720}) {
                quint32 count;
                stream >> count;
                check(count >= Warm + Frames + 3 && count <= Warm + Frames + 5, "invalid clip length");
                Clip clip(count);
                for (auto &packet : clip) {
                    stream >> packet;
                    check(stream.status() == QDataStream::Ok && !packet.isEmpty() &&
                          packet.size() <= wire::MaxJpeg, "bad packet");
                }
                Scene scene(h);
                for (int i = 1; i <= rounds; ++i) scene.replay(decoder, clip, i, QDir(args[3]));
            }
            check(stream.atEnd(), "trailing packets");
        }
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "gpu_bench: %s\n", e.what());
        return 1;
    }
}
