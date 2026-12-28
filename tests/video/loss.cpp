// Local SRP1 datagrams, real end-to-end TLS, fixed H.264 access units.
// No desktop capture or injected system input. The small reverse markers
// measure an ordered request/reply over the same stream as the pictures.
#include "document.h"
#include "lan.h"
#include "loss_link.h"
#include "punch.h"
#include "relayprotocol.h"
#include "video.h"
#include <sr/stream_control.h>
#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QGuiApplication>
#include <QNetworkProxy>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <cstdio>

namespace {
constexpr int Count = 120, Fps = 30;
struct Scenario {
    const char *name;
    int kbps, reverse, rtt, jitter, loss, burst = 1, outage = 0, height = 720;
};
constexpr Scenario Cases[] = {
    {"clean", 4000, 768, 80, 0, 0},
    {"jitter", 4000, 768, 80, 18, 0},
    {"one", 4000, 768, 80, 12, 10},
    {"three", 4000, 768, 80, 12, 30},
    {"burst", 4000, 768, 80, 12, 30, 4},
    {"pause", 4000, 768, 80, 12, 0, 1, 1000},
    {"pause3", 4000, 768, 80, 12, 0, 1, 3000},
    {"long", 4000, 768, 200, 18, 10},
    {"hd", 8000, 1200, 100, 12, 30, 1, 0, 1080}
};

int rate(int height) { return height == 720 ? 1800 : 4000; }
using Clip = QList<QByteArray>;
bool generate(const QString &path)
{
    auto doc = scrollingDocument();
    QFile file(path);
    if (doc.isNull() || !file.open(QIODevice::WriteOnly)) return false;
    QDataStream out(&file);
    for (int h : {720, 1080}) {
        codec::VideoEncoder encoder;
        codec::VideoDecoder decoder;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        qint64 total = 0;
        for (int i = 0; i < Count; ++i) {
            const auto frame = doc.copy(0, i * 9, 1920, 1080);
            const auto bytes = encoder.encode(frame, {h, Fps, rate(h)});
            if (bytes.isEmpty() || !encoder.backend().contains("MF")
                || decoder.decode(bytes).size() != QSize(h * 16 / 9, h)) return false;
            total += bytes.size();
            hash.addData(bytes);
            out << bytes;
        }
        qInfo() << h << encoder.backend() << decoder.backend() << total << hash.result().toHex();
    }
    return out.status() == QDataStream::Ok;
}

QByteArray header(char type, int id)
{
    QByteArray data(5, type);
    qToBigEndian(quint32(id), data.data() + 1);
    return data;
}

int p95(QList<int> values)
{
    if (values.empty()) return -1;
    std::sort(values.begin(), values.end());
    return values[(values.size() * 95 - 1) / 100];
}

bool run(const Scenario &s, quint32 seed, const Clip &clip)
{
    const QHostAddress loop(QHostAddress::LocalHost);
    QEventLoop events;
    PunchServer server;
    LossLink link;
    if (!server.bind(loop, 0) || !link.setup(server.port())) return false;
    const auto secret = relay::nonce(), key = lan::normalizeCode(lan::newCode());
    server.allow(secret);
    Punch host, viewer;
    QSslSocket *a = nullptr, *b = nullptr;
    QTimer pulse;
    pulse.setTimerType(Qt::PreciseTimer);
    QElapsedTimer timer;
    sr::session::StreamControl flow;
    flow.reset({s.height, Fps, rate(s.height)}, false);
    QByteArray up, down;
    QList<int> sent, times, delay, gaps, probes, echo;
    int lastSent = -100, acked = 0;
    bool ok = true, done = false;
    const auto fail = [&] { ok = false; events.quit(); };
    const auto start = [&] {
        if (timer.isValid() || !a || !b || !a->isEncrypted() || !b->isEncrypted()) return;
        if (!lan::verified(*a) || !lan::verified(*b)) return fail();
        link.begin(s.kbps, s.reverse, s.rtt, s.jitter, s.loss, s.burst, s.outage, seed);
        timer.start();
        pulse.start(1);
    };
    QObject::connect(&host, &Punch::failed, &events, fail);
    QObject::connect(&viewer, &Punch::failed, &events, fail);
    QObject::connect(&host, &Punch::ready, &events, [&](QSslSocket *socket) {
        a = socket;
        if (!lan::configure(a, key, true)) return fail();
        QObject::connect(a, &QSslSocket::encrypted, &events, start);
        QObject::connect(a, &QSslSocket::readyRead, &events, [&] {
            up += a->readAll();
            while (up.size() >= 5) {
                const auto n = int(qFromBigEndian<quint32>(up.constData() + 1));
                if (up[0] == 'A') {
                    if (n != acked || !flow.ack(timer.elapsed())) return fail();
                    ++acked;
                } else if (up[0] == 'P') {
                    if (a->write(header('E', n)) != 5) return fail();
                } else return fail();
                up.remove(0, 5);
            }
        });
        a->startServerEncryption();
    });
    QObject::connect(&viewer, &Punch::ready, &events, [&](QSslSocket *socket) {
        b = socket;
        if (!lan::configure(b, key, false)) return fail();
        QObject::connect(b, &QSslSocket::encrypted, &events, start);
        QObject::connect(b, &QSslSocket::readyRead, &events, [&] {
            down += b->readAll();
            while (down.size() >= 5) {
                const auto n = int(qFromBigEndian<quint32>(down.constData() + 1));
                const int now = int(timer.elapsed());
                if (down[0] == 'E') {
                    if (n != echo.size() || n >= probes.size()) return fail();
                    echo.append(now - probes[n]);
                    down.remove(0, 5);
                    continue;
                }
                if (down[0] != 'V' || n != times.size() || n >= sent.size()) return fail();
                const int size = int(clip[n].size());
                if (down.size() < 5 + size) return;
                if (QByteArrayView(down).sliced(5, size) != clip[n]) return fail();
                if (n) gaps.append(now - times.back());
                times.append(now);
                delay.append(now - sent[n]);
                if (b->write(header('A', n)) != 5) return fail();
                down.remove(0, 5 + size);
            }
        });
        b->startClientEncryption();
    });
    QObject::connect(&pulse, &QTimer::timeout, &events, [&] {
        const int now = int(timer.elapsed());
        if (acked == Count && echo.size() == probes.size()) {
            done = true;
            pulse.stop();
            QTimer::singleShot(300, &events, &QEventLoop::quit);
            return;
        }
        if (flow.stalled(now)) return fail();
        const int n = int(sent.size());
        if (n == Count || now - lastSent < 33 || !flow.ready(now, a->bytesToWrite())) return;
        if (n % 3 == 0) {
            if (b->write(header('P', int(probes.size()))) != 5) return fail();
            probes.append(now);
        }
        lastSent = now;
        sent.append(now);
        const auto message = header('V', n) + clip[n];
        if (!flow.push(now, int(clip[n].size()), false)
            || a->write(message) != message.size()) fail();
    });
    QTimer::singleShot(60000, &events, fail);
    host.start(loop, link.port(0), secret, true);
    viewer.start(loop, link.port(1), secret, false);
    events.exec();
    QObject::disconnect(&host, nullptr, &events, nullptr);
    QObject::disconnect(&viewer, nullptr, &events, nullptr);
    const auto &x = link.stats[0], &y = link.stats[1];
    const auto maximum = [](const QList<int> &v) { return v.empty() ? -1 : *std::max_element(v.begin(), v.end()); };
    const int slow = int(std::count_if(gaps.begin(), gaps.end(), [](int gap){ return gap > 150; }));
    const bool success = ok && done && times.size() == Count && !x.sendErrors && !y.sendErrors;
    auto held = x.heldNs;
    std::sort(held.begin(), held.end());
    const auto wait = [&](int quantile) {
        return held.isEmpty() ? -1.0 : held[(held.size() * quantile - 1) / 100] / 1e6;
    };
    std::printf("%s,%u,%d,%d,%d,%d,%d,%.2f,%d,%d,%d,%d,%d,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%d,%.3f,%.3f,%.3f,%d\n",
        s.name, seed, int(success), s.height, int(times.size()), acked, int(echo.size()),
        times.empty() ? 0.0 : 1000.0 * times.size() / std::max(1, times.back()),
        p95(delay), p95(gaps), maximum(gaps), slow, p95(echo),
        x.bytes + y.bytes, x.retries + y.retries, x.dropped + y.dropped, x.overflow + y.overflow,
        x.reordered + y.reordered, x.duplicates + y.duplicates, x.gapMs, x.maxGapMs,
        x.sendErrors + y.sendErrors, x.data + y.data, int(held.size()), wait(95), wait(99), wait(100),
        int(held.end() - std::upper_bound(held.begin(), held.end(), 150000000LL)));
    std::fflush(stdout);
    return success;
}
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == "generate") return generate(args[2]) ? 0 : 1;
    if (args.size() < 4 || !lan::initTls()) return 2;
    QFile file(args[1]);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 32 * 1024 * 1024) return 2;
    QDataStream in(&file);
    Clip clips[2];
    for (auto &clip : clips) {
        for (int i = 0; i < Count; ++i) {
            QByteArray bytes;
            in >> bytes;
            if (in.status() != QDataStream::Ok || bytes.isEmpty()) return 2;
            clip.append(std::move(bytes));
        }
    }
    if (!in.atEnd()) return 2;
    std::puts("scenario,seed,ok,height,frames,acks,echoes,fps,delay_p95,gap_p95,gap_max,over150,echo_p95,wire_bytes,retries,dropped,overflow,reordered,duplicates,gap_ms,gap_longest,send_errors,data,ordered,hold_p95,hold_p99,hold_max,hold_over150");
    bool ok = true;
    for (int i = 3; i < args.size(); ++i) {
        const auto it = std::find_if(std::begin(Cases), std::end(Cases),
            [&](const auto &s) { return args[i] == s.name; });
        if (it == std::end(Cases)) return 2;
        if (!run(*it, args[2].toUInt(), clips[it->height == 1080])) ok = false;
    }
    return ok ? 0 : 1;
}
