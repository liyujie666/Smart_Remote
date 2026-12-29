// Offscreen hardware codec comparison. No capture, pacing sleeps or network.
#include "document.h"
#include "hevc.h"
#include "measure.h"
#include "mixed.h"
#include "video.h"
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <vector>

namespace {
struct Mean {
    qint64 sum = 0, count = 0;
    void add(int error) { sum += error; ++count; }
    double value() const { return count ? double(sum) / count : -1.; }
};

int luma(QRgb c)
{
    return (77 * qRed(c) + 150 * qGreen(c) + 29 * qBlue(c) + 128) >> 8;
}

struct Quality {
    Mean text, edge, squared, color, line;
    // Pool pixels across sampled frames. Signed gradient error is the
    // difference of adjacent luma residuals, measured in both axes.
    void measure(const QImage &source, const QImage &decoded, bool mixed, int top)
    {
        struct Pixel { int y, error; };
        std::array<Pixel, 1920> above{};
        const int textWidth = mixed ? 960 : 1920;
        for (int y = 0; y < 1080; ++y) {
            const auto a = reinterpret_cast<const QRgb *>(source.constScanLine(y));
            const auto b = reinterpret_cast<const QRgb *>(decoded.constScanLine(y));
            const int row = (top + y) % 480;
            Pixel left{};
            for (int x = 0; x < 1920; ++x) {
                const int v = luma(a[x]), error = v - luma(b[x]);
                squared.add(error * error);
                if (x < textWidth) {
                    if (mixed ? v < 170 : v > 75) text.add(std::abs(error));
                } else if (row < 320) {
                    color.add(std::abs(qRed(a[x]) - qRed(b[x])));
                    color.add(std::abs(qGreen(a[x]) - qGreen(b[x])));
                    color.add(std::abs(qBlue(a[x]) - qBlue(b[x])));
                }
                // Only reference edges >= 40. Never compare across panels
                // or across the color plot / thin-line chart boundary.
                if (x < textWidth || row >= 320) {
                    auto &gradient = x < textWidth ? edge : line;
                    if (x && x != textWidth && std::abs(v - left.y) >= 40)
                        gradient.add(std::abs(error - left.error));
                    if (y && (x < textWidth || row > 320) && std::abs(v - above[x].y) >= 40)
                        gradient.add(std::abs(error - above[x].error));
                }
                above[x] = left = {v, error};
            }
        }
    }
    void print() const
    {
        // -1 means the document has no matching region.
        std::printf(",%.4f,%.4f,%.4f,%.4f,%.4f", text.value(), edge.value(),
                    10 * std::log10(65025. / squared.value()), color.value(), line.value());
    }
};

// Submit exactly one desktop, then exhaust the production encoder's
// refinement allowance. No timing or network eligibility is simulated.
bool still(const QImage &doc, bool mixed, int offset, bool hevc, const QString &preview)
{
    codec::VideoEncoder encoder;
    codec::VideoDecoder decoder;
    codec::VideoSettings settings;
    settings.hevc = hevc;
    settings.adaptive = true;
    const auto source = doc.copy(0, offset, 1920, 1080);
    const char *scene = mixed ? "mixed" : "code";
    QImage last;
    for (int i = 0; ; ++i) {
        const auto packet = i ? encoder.refine(settings) : encoder.encode(source, settings);
        if (packet.isEmpty()) {
            if (i < 2) return false;
            break;
        }
        codec::DisplayFrame output;
        if (!decoder.decodeQueued(packet, false, true, {}, output, hevc) ||
            output.image.size() != source.size() || !decoder.backend().contains("D3D11")) return false;
        last = output.image;
        Quality q;
        q.measure(source, last, mixed, offset);
        std::printf("%s,%d,%s,%d,%d", scene, offset, hevc ? "hevc_mf" : "mf", i, int(packet.size()));
        q.print();
        std::putchar('\n');
    }
    if (!preview.isEmpty() && !offset) {
        const auto name = QDir(preview).filePath(QString::fromLatin1(scene) + "-still-");
        if (!source.save(name + "source.png") || !last.save(name + (hevc ? "hevc.png" : "avc.png"))) return false;
    }
    return true;
}

bool run(const QImage &doc, bool mixed, int offset, int h, int fps, int kbps, const QString &preview)
{
    const char *scene = mixed ? "mixed" : "code";
    codec::VideoEncoder encoder;
    codec::VideoDecoder decoder;
    Quality first, total;
    std::vector<double> times;
    qint64 bytes = 0;
    int keys = 0, peak = 0, firstBytes = 0, restPeak = 0, samples = 0, textFrames = 0;
    const int frames = fps * 4;
    codec::VideoSettings settings{h, fps, kbps, true};
    settings.hevc = QCoreApplication::arguments().contains("--hevc");
    settings.adaptive = fps == 60; // The startup probe uses the default adaptive profile.
    // Simulate entry to the retained-size rung, including its HRD budget.
    settings.textProfile = h == 1080 && fps <= 30 && qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_DETAIL") != 1;
    for (int i = 0; i < frames; ++i) {
        // Exact source time i/fps, starting at t=0. Neither encoder speed
        // nor metric collection affects the scroll or the selected frames.
        const int top = offset + 270 * i / fps;
        const auto source = doc.copy(0, top, 1920, 1080);
        QElapsedTimer timer;
        timer.start();
        const auto packet = encoder.encode(source, settings);
        const double ms = timer.nsecsElapsed() / 1e6;
        textFrames += encoder.textDesktop();
        codec::DisplayFrame output;
        codec::HevcPicture picture;
        if (!decoder.decodeQueued(packet, false, true, {}, output, settings.hevc) ||
            (settings.hevc && !codec::hevcPicture(packet, picture))) return false;
        auto image = output.image;
        if (!encoder.backend().contains("MF") ||
            !decoder.backend().contains("D3D11") || image.size() != QSize(h * 16 / 9, h)) {
            std::fprintf(stderr, "Hardware codec failed: %s %dp%d %d offset %d frame %d (%s / %s)\n",
                         scene, h, fps, kbps, offset, i, encoder.backend().toUtf8().constData(),
                         decoder.backend().toUtf8().constData());
            return false;
        }
        const int size = int(packet.size());
        bytes += size;
        keys += int(settings.hevc ? picture.idr : idr(packet));
        peak = std::max(peak, size);
        if (!i) firstBytes = size;
        else {
            restPeak = std::max(restPeak, size);
            times.push_back(ms);
        }
        const bool save = !preview.isEmpty() && !offset && i == 44; // frame 45, one-based
        if (i % 3 && !save) continue;
        if (image.size() != source.size())
            image = image.scaled(source.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        image = image.convertToFormat(QImage::Format_RGB32);
        if (image.isNull()) return false;
        if (i % 3 == 0) {
            total.measure(source, image, mixed, top);
            ++samples;
            if (!i) first = total;
        }
        if (save) {
            const QString name = QDir(preview).filePath(QString("%1-%2p%3-%4-f45-")
                .arg(QString::fromLatin1(scene)).arg(h).arg(fps).arg(kbps))
                + (settings.hevc ? "hevc-" : "");
            if (!source.save(name + "source.png") || !image.save(name + "decoded.png")) return false;
        }
    }
    std::sort(times.begin(), times.end());
    const double mean = std::accumulate(times.begin(), times.end(), 0.) / times.size();
    const double p95 = times[(95 * times.size() + 99) / 100 - 1];
    std::printf("%s,%d,%s,%d,%d,%d,%d,%d,%d,%.3f,%d,%d,%d,%d,%.4f,%.4f",
        scene, offset, settings.hevc ? "hevc_mf" : encoder.backend().contains("FFmpeg") ? "ffmpeg_mf" : "mf",
        h, fps, kbps, frames, samples, textFrames, .008 * bytes * fps / frames, keys, peak,
        firstBytes, restPeak, mean, p95);
    first.print();
    total.print();
    std::putchar('\n');
    std::fflush(stdout);
    return true;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const bool startup = app.arguments().contains("--startup");
    const QString preview = qEnvironmentVariable("SR_DETAIL_PREVIEW");
    if (!preview.isEmpty() && !QDir().mkpath(preview)) return 1;
    if (app.arguments().contains("--still")) {
        std::puts("scene,offset,backend,refinements,bytes,text_mae,edge_mae,y_psnr,color_rgb_mae,line_mae");
        for (bool mixed : {false, true}) {
            const auto doc = mixed ? mixedDocument() : scrollingDocument();
            if (doc.isNull()) return 2;
            for (int offset : {0, 23, 46})
                if (!still(doc, mixed, offset, app.arguments().contains("--hevc"), preview)) return 3;
        }
        return 0;
    }
    std::puts("scene,offset,backend,height,fps,target_kbps,frames,samples,text_frames,actual_kbps,idrs,peak_bytes,"
              "first_bytes,rest_peak_bytes,rest_mean_ms,rest_p95_ms,first_text_mae,first_edge_mae,"
              "first_y_psnr,first_color_rgb_mae,first_line_mae,text_mae,edge_mae,y_psnr,color_rgb_mae,line_mae");
    for (bool mixed : {false, true}) {
        const auto doc = mixed ? mixedDocument() : scrollingDocument();
        if (doc.isNull()) return 2;
        for (int offset : {0, 23, 46}) {
            if (startup) {
                if (!run(doc, mixed, offset, 1080, 60, 12000, preview)) return 3;
                continue;
            }
            if (!run(doc, mixed, offset, 1080, 45, 4200, preview) ||
                !run(doc, mixed, offset, 720, 30, 1800, preview) ||
                !run(doc, mixed, offset, 1080, 30, 1800, preview) ||
                // Reference for the cost of trading half the refresh rate for detail.
                !run(doc, mixed, offset, 1080, 15, 1800, {}) ||
                // Lower edge of the retained profile. Compare its measured
                // payload with the original 720p30 at a 1.8 Mbps target.
                !run(doc, mixed, offset, 1080, 30, 1600, {})) return 3;
        }
    }
}
