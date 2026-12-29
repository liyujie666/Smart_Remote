// Paired, stop-and-wait TLS loopback. Report encoded bytes per second of
// source video, not per second of wall clock spent computing quality metrics.
#include "document.h"
#include "mixed.h"
#include "session.h"
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr int Fps = 60, Frames = Fps * 3;
struct Quality {
    qint64 pixels = 0, squared = 0, edges = 0, gradient = 0;
    static int y8(QRgb c) { return (77*qRed(c) + 150*qGreen(c) + 29*qBlue(c) + 128) >> 8; }
    void measure(const QImage &ref, const QImage &out)
    {
        struct Pixel { int y, error; };
        std::vector<Pixel> above(ref.width());
        for (int row = 0; row < ref.height(); ++row) {
            auto a = reinterpret_cast<const QRgb *>(ref.constScanLine(row));
            auto b = reinterpret_cast<const QRgb *>(out.constScanLine(row));
            Pixel left{};
            for (int x = 0; x < ref.width(); ++x) {
                int v = y8(a[x]), error = v - y8(b[x]);
                squared += error * error;
                if (x && std::abs(v-left.y) >= 40) {
                    ++edges;
                    gradient += std::abs(error-left.error);
                }
                if (row && std::abs(v-above[x].y) >= 40) {
                    ++edges;
                    gradient += std::abs(error-above[x].error);
                }
                above[x] = left = {v, error};
            }
        }
        pixels += ref.width() * ref.height();
    }
};

template<class Predicate> bool waitFor(Predicate ready)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        if (timer.elapsed() > 5000) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        if (!ready()) QThread::msleep(1);
    }
    return true;
}

struct Times {
    std::vector<double> enc, dec, total;
    double first = 0, firstEnc = 0, firstDec = 0;
    static double quantile(std::vector<double> &ms, int pct)
    {
        std::sort(ms.begin(), ms.end());
        return ms[(pct*ms.size()+99)/100-1];
    }
};

bool run(const QImage &doc, const char *scene, int offset, int mbps, bool hevc)
{
    const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
    Session host(loop, 0);
    host.configureVideo(1080, Fps, mbps, hevc ? 0 : 3, false);
    host.host("127.0.0.1");
    Session viewer(loop, host.listeningPort());
    viewer.join("127.0.0.1", host.code());
    if (!waitFor([&] { return host.state() == Session::Authorizing; })) return false;
    host.approve(false);
    if (!waitFor([&] { return viewer.state() == Session::Viewing; })) return false;
    const auto settings = host.videoSettings();
    if (settings.hevc != hevc || settings.bitrateKbps != mbps*1000) return false;
    codec::VideoEncoder encoder;
    codec::VideoDecoder decoder;
    Quality q;
    Times times;
    qint64 bytes = 0;
    int count = 0, peak = 0;
    QElapsedTimer clock;
    QImage decoded;
    double decMs = 0, totalMs = 0;
    bool valid = true;
    QEventLoop ack;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &ack, &QEventLoop::quit);
    QObject::connect(&host, &Session::frameAcknowledged, &ack, [&] { ++count; ack.quit(); });
    QObject::connect(&viewer, &Session::frameReceived, &ack, [&](const QByteArray &au, bool tag) {
        const auto rx = clock.nsecsElapsed();
        codec::DisplayFrame image;
        valid = tag == hevc && decoder.decodeQueued(au, false, true, {}, image, tag);
        auto done = clock.nsecsElapsed();
        decMs = (done-rx)/1.e6;
        totalMs = done/1.e6;
        decoded = image.image;
        viewer.frameDecoded();
    });
    for (int i = 0; i < Frames; ++i) {
        const auto ref = doc.copy(0, offset + 270*i/Fps, 1920, 1080);
        if (!waitFor([&] { return host.canSendFrame(); })) return false;
        decoded = {};
        clock.start();
        auto packet = encoder.encode(ref, settings);
        const double encMs = clock.nsecsElapsed()/1.e6;
        if (packet.isEmpty() || !encoder.backend().contains("MF") || encoder.backend().contains("FFmpeg") ||
            !encoder.backend().startsWith(hevc ? "H.265" : "H.264")) return false;
        if (hevc) packet.prepend(reinterpret_cast<const char *>(sr::wire::HevcPrefix.data()),
                                 sr::wire::HevcPrefix.size());
        bytes += packet.size();
        peak = std::max(peak, int(packet.size()));
        timeout.start(5000);
        host.sendFrame(packet);
        if (count == i) ack.exec();
        timeout.stop();
        if (!valid || count != i+1 || decoded.size() != ref.size() ||
            !decoder.backend().contains("D3D11") || decoded.format() != QImage::Format_RGB32) return false;
        if (i == 0) {
            times.first = totalMs;
            times.firstEnc = encMs;
            times.firstDec = decMs;
        } else {
            times.enc.push_back(encMs);
            times.dec.push_back(decMs);
            times.total.push_back(totalMs);
        }
        if (i % 3 == 0) q.measure(ref, decoded);
        if (i == 60 && !offset && qEnvironmentVariableIsSet("SR_CODEC_SAMPLES")) {
            QDir dir(qEnvironmentVariable("SR_CODEC_SAMPLES"));
            const auto stem = QString::fromLatin1(scene);
            const auto filename = stem + (hevc ? "-hevc-" : "-avc-") + QString::number(mbps) + ".png";
            if (!decoded.save(dir.filePath(filename)) ||
                (!hevc && mbps == 12 && !ref.save(dir.filePath(stem + "-source.png")))) return false;
        }
    }
    host.stop();
    if (!q.edges || !q.squared) return false;
    std::printf("%s,%d,%s,%d,%d,%lld,%.4f,%d,%.4f,%.4f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n",
                scene, offset, hevc ? "H265" : "H264", mbps, count, static_cast<long long>(bytes),
                8.e-6*bytes*Fps/Frames, peak, 10*std::log10(65025.*q.pixels/q.squared),
                double(q.gradient)/q.edges, times.first, times.firstEnc, times.firstDec, Times::quantile(times.enc,50),
                Times::quantile(times.dec,50), Times::quantile(times.total,50), Times::quantile(times.total,95));
    std::fflush(stdout);
    return true;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    if (!lan::initTls() || !codec::VideoDecoder::supportsHevc()) {
        std::fputs("Requires Qt OpenSSL and D3D11 HEVC Main hardware support.\n", stderr);
        return 2;
    }
    const auto code = scrollingDocument(), mixed = mixedDocument();
    if (code.isNull() || mixed.isNull()) {
        std::fputs("Requires Consolas and Microsoft YaHei. Check QT_QPA_FONTDIR.\n", stderr);
        return 3;
    }
    std::puts("scene,offset,codec,target_mbps,frames,payload_bytes,actual_mbps,peak_bytes,psnr_y_db,edge_mae,first_ms,first_enc_ms,first_dec_ms,enc_p50_ms,dec_p50_ms,tls_p50_ms,tls_p95_ms");
    const int rounds = app.arguments().contains("--quick") ? 1 : 3;
    for (int i = 0; i < rounds; ++i) for (bool chart : {false, true}) {
        // 11 Mbps HEVC is an additional near-matched payload comparison
        // with 12 Mbps AVC, based on the initial same-target results.
        for (int mbps : {6, 9, 12, 11}) for (bool second : {false, true}) {
            const bool hevc = second ^ bool((i+mbps+chart) % 2);
            if (mbps == 11 && !hevc) continue;
            const char *scene = chart ? "mixed" : "code";
            if (!run(chart ? mixed : code, scene, i*23, mbps, hevc)) {
                std::fprintf(stderr, "Failed %s offset %d %d Mbps %s\n", scene, i*23, mbps, hevc ? "HEVC" : "AVC");
                return 4;
            }
        }
    }
}
