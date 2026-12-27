#include "session.h"
#include "video.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QPainter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <algorithm>
#include <deque>
#include <iostream>
#include <vector>
#include <windows.h>
#include <psapi.h>

namespace {
using Samples = std::vector<qint64>;
struct Stats {
    Samples first, decode, ack;
    int sent = 0, deferred = 0, peakPending = 0;
};

void report(const char *name, Samples &ns)
{
    std::sort(ns.begin(), ns.end());
    const auto n = ns.size();
    const auto median = (ns[(n - 1) / 2] + ns[n / 2]) / 2e6;
    const auto p95 = ns[(95 * n + 99) / 100 - 1] / 1e6;
    std::cout << name << "_ms p50=" << median << " p95=" << p95 << " n=" << n << '\n';
}

// Encode once, outside all timing windows. Each round starts with the same IDR.
QList<QByteArray> packets(bool jpeg, int count)
{
    codec::VideoEncoder encoder;
    QImage base(1280, 720, QImage::Format_RGB32);
    base.fill(QColor(23, 28, 38));
    QPainter lines(&base);
    for (int y = 12; y < 710; y += 24)
        for (int x = 12; x < 1200; x += 90)
            lines.fillRect(x, y, 15 + (x + y) % 55, 8, QColor(135, 155, 190));
    lines.end();
    QList<QByteArray> result;
    for (int i = 0; i < count; ++i) {
        QImage image = base;
        QPainter(&image).fillRect(10 + i * 13 % 900, 90, 330, 240, QColor(38, 102, 175));
        auto packet = encoder.encode(image, {720, 60, 12000, false, jpeg});
        if (packet.isEmpty() || packet.startsWith("\xff\xd8") != jpeg) return {};
        result.push_back(std::move(packet));
    }
    return result;
}

bool roundTrip(const QList<QByteArray> &frames, Stats &stats)
{
    QTemporaryDir profiles("profiles-XXXXXX");
    if (!profiles.isValid()) return false;
    const QList<lan::Endpoint> endpoints{{QHostAddress::LocalHost, 8}};
    Session host(endpoints, 0, profiles.filePath("host.dat"));
    host.configureVideo(720, 60, 12, frames.front().startsWith("\xff\xd8") ? 2 : 1, false);
    host.host("127.0.0.1");
    if (host.state() != Session::Listening) return false;
    Session viewer(endpoints, host.listeningPort(), profiles.filePath("viewer.dat"));
    codec::VideoDecoder decoder;
    QElapsedTimer clock;
    QEventLoop loop;
    QTimer capture;
    capture.setTimerType(Qt::PreciseTimer);
    capture.setInterval(16);
    std::deque<qint64> pending;
    int sent = 0, decoded = 0;
    auto submit = [&] {
        if (sent == frames.size()) return;
        if (!host.canSendFrame()) {
            ++stats.deferred; // retry the same packet, never drop an H.264 reference
            return;
        }
        ++stats.sent;
        pending.push_back(clock.nsecsElapsed());
        stats.peakPending = std::max(stats.peakPending, int(pending.size()));
        host.sendFrame(frames.at(sent++));
        if (sent == frames.size()) capture.stop();
    };
    QObject::connect(&capture, &QTimer::timeout, &loop, submit);
    QObject::connect(&host, &Session::stateChanged, &loop, [&] {
        if (host.state() == Session::Authorizing) host.approve(false, false);
        if (host.state() == Session::Idle) loop.exit(1);
    }, Qt::QueuedConnection);
    QObject::connect(&viewer, &Session::stateChanged, &loop, [&] {
        if (viewer.state() == Session::Viewing && !sent) {
            capture.start();
            submit();
        }
        if (viewer.state() == Session::Idle) loop.exit(1);
    }, Qt::QueuedConnection);
    QObject::connect(&viewer, &Session::frameReceived, &loop, [&](const QByteArray &packet) {
        if (decoded >= sent || packet != frames.at(decoded)) return loop.exit(1);
        const auto start = clock.nsecsElapsed();
        const auto image = decoder.decode(packet, false);
        const auto end = clock.nsecsElapsed();
        if (image.size() != QSize(1280, 720)) return loop.exit(1);
        if (decoded == 0) stats.first.push_back(end);
        ++decoded;
        stats.decode.push_back(end - start);
        viewer.frameDecoded();
    });
    QObject::connect(&host, &Session::frameAcknowledged, &loop, [&] {
        if (pending.empty()) return loop.exit(1);
        stats.ack.push_back(clock.nsecsElapsed() - pending.front());
        pending.pop_front();
        if (pending.empty() && sent == frames.size()) loop.quit();
    });
    QTimer::singleShot(15000, &loop, [&] { loop.exit(1); });
    clock.start();
    viewer.join("127.0.0.1", host.code());
    if (viewer.state() == Session::Idle) return false;
    const int result = loop.exec();
    host.stop();
    viewer.stop();
    return result == 0 && decoded == frames.size() && pending.empty();
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    if (argc != 4 || !lan::initTls()) return 1;
    const int rounds = QByteArray(argv[2]).toInt(), count = QByteArray(argv[3]).toInt();
    const QByteArray codecName(argv[1]);
    if (rounds < 1 || rounds > 100 || count < 2 || count > 120 ||
        (codecName != "h264" && codecName != "jpeg")) return 1;
    const auto frames = packets(codecName == "jpeg", count);
    if (frames.isEmpty()) return 2;
    QCryptographicHash digest(QCryptographicHash::Sha256);
    for (const auto &packet : frames) digest.addData(packet);
    std::cout << "packets_sha256=" << digest.result().toHex().constData() << '\n';
    Stats stats;
    for (int i = 0; i < rounds; ++i) {
        if (!roundTrip(frames, stats)) {
            std::cerr << "Session failure " << i + 1 << " sent=" << stats.sent
                      << " decoded=" << stats.decode.size() << " acked=" << stats.ack.size() << '\n';
            return 3;
        }
    }
    PROCESS_MEMORY_COUNTERS memory{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) return 4;
    std::cout << argv[1] << " rounds=" << rounds << " sent=" << stats.sent
              << " decoded=" << stats.decode.size() << " acked=" << stats.ack.size()
              << " dropped=" << stats.sent - int(stats.decode.size())
              << " deferred=" << stats.deferred << " peak_pending=" << stats.peakPending
              << " peak_working_set_MiB=" << memory.PeakWorkingSetSize / 1048576.0 << '\n';
    report("join_to_first_decode", stats.first);
    report("decode", stats.decode);
    report("send_to_ack", stats.ack);
}
