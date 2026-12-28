// gpu_quality old-png current-png > quality.csv
// Compare each gpu_bench readback to its own uncompressed source at display size.
#include "document.h"
#include "measure.h"
#include <QDir>
#include <QGuiApplication>
#include <cstdio>
#include <vector>

namespace {
QImage bars()
{
    constexpr Qt::GlobalColor colors[] = {Qt::white, Qt::red, Qt::green, Qt::blue,
                                          Qt::yellow, Qt::cyan, Qt::magenta, Qt::black};
    QImage image(1920, 1080, QImage::Format_RGB32);
    QPainter p(&image);
    for (int i = 0; i < 8; ++i) p.fillRect(i * 240, 0, 240, 1080, colors[i]);
    return image;
}

void measure(const QImage &ref, const QImage &image, bool colorBars)
{
    // Same luma weights, foreground threshold and signed gradient errors as
    // detail.cpp. Channel bias is rendered minus source, over the full image.
    const auto y8 = [](QRgb c) { return (77*qRed(c) + 150*qGreen(c) + 29*qBlue(c) + 128) >> 8; };
    struct Pixel { int y, error; };
    std::vector<Pixel> above(ref.width());
    qint64 squared = 0, edges = 0, gradient = 0, rgb = 0, red = 0, green = 0, blue = 0;
    for (int y = 0; y < ref.height(); ++y) {
        const auto a = reinterpret_cast<const QRgb *>(ref.constScanLine(y));
        const auto b = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        Pixel left{};
        for (int x = 0; x < ref.width(); ++x) {
            const int r = qRed(b[x]) - qRed(a[x]), g = qGreen(b[x]) - qGreen(a[x]);
            const int d = qBlue(b[x]) - qBlue(a[x]);
            red += r;
            green += g;
            blue += d;
            rgb += std::abs(r) + std::abs(g) + std::abs(d);
            const int v = y8(a[x]), error = y8(b[x]) - v;
            squared += error * error;
            const auto edge = [&](Pixel other) {
                if (std::abs(v - other.y) < 40) return;
                gradient += std::abs(error - other.error);
                ++edges;
            };
            if (x) edge(left);
            if (y) edge(above[x]);
            left = above[x] = {v, error};
        }
    }
    const double n = ref.width() * ref.height();
    std::printf("%.5f,", 10 * std::log10(65025. * n / squared));
    if (!colorBars) std::printf("%.5f", textError(ref, image));
    std::printf(",%.5f,%.5f,%.5f,%.5f,%.5f,", edges ? double(gradient) / edges : -1,
                rgb / (3 * n), red / n, green / n, blue / n);
    if (colorBars) {
        for (int i = 0; i < 8; ++i) {
            const auto c = image.pixel((2 * i + 1) * image.width() / 16, image.height() / 2);
            std::printf("%s%06X", i ? "|" : "", c & 0xffffffu);
        }
    }
    std::putchar('\n');
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 3) return std::fprintf(stderr, "usage: gpu_quality old-png current-png\n"), 1;
    const auto doc = scrollingDocument();
    if (doc.isNull()) return std::fprintf(stderr, "Consolas required\n"), 1;
    std::puts("version,height,scene,top,y_psnr_db,text_mae,edge_mae,rgb_mae,r_bias,g_bias,b_bias,bars_WRGBYCMK");
    for (int h : {1080, 720}) {
        const QSize size(h * 16 / 9, h);
        // gpu.cpp saves the last timed scroll (zero-based 12 + 180 - 1),
        // then a new still at top 23 and the last refinement of that still.
        constexpr int last = 12 + 180 - 1;
        const int scroll = last * 270 / (h == 1080 ? 60 : 30);
        struct Frame { const char *name; int top; };
        const Frame frames[] = {{"scroll", scroll}, {"still", 23}, {"refined", 23}, {"bars", -1}};
        for (const auto &frame : frames) {
            auto ref = frame.top < 0 ? bars() : doc.copy(0, frame.top, 1920, 1080);
            if (ref.size() != size)
                ref = ref.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            ref = ref.convertToFormat(QImage::Format_RGB32);
            for (int i : {1, 2}) {
                const auto path = QDir(args[i]).filePath(QString("%1-%2.png").arg(h).arg(frame.name));
                const auto image = QImage(path).convertToFormat(QImage::Format_RGB32);
                if (image.size() != size || ref.size() != size) {
                    std::fprintf(stderr, "Missing image or wrong size: %s\n", qPrintable(path));
                    return 1;
                }
                std::printf("%s,%d,%s,%d,", i == 1 ? "old" : "current", h, frame.name, frame.top);
                measure(ref, image, frame.top < 0);
            }
        }
    }
}
