// control_bench clip.bin seed clean forward three burst one hd jitter
// Instead of clip.bin use "marker" for live 1080p encoding and decoding,
// or "marker-ready" to start the input schedule after the first decode.
// Neither mode captures the real desktop or injects system input.
#include "feedback_marker.h"
#include <QGuiApplication>
#include "lan.h"
#include "loss_link.h"
#include "protocol.h"
#include "punch.h"
#include "relayprotocol.h"
#ifndef CONTROL_BASELINE
#include "controlchannel.h"
#if !defined(FEEDBACK_BASELINE) && !defined(VIDEO_BASELINE)
#include "videochannel.h"
#define HAVE_VIDEO_CHANNEL
#endif
#endif
#include <sr/stream_control.h>
#include <QCoreApplication>
#include <QDataStream>
#include <QEventLoop>
#include <QFile>
#include <QWinEventNotifier>
#include <windows.h>
#include <algorithm>
#include <cstdio>

namespace {
using wire::Type;
using Clip = QList<QByteArray>;
using Times = QList<qint64>;
constexpr int Frames = 120, Inputs = 96, Fps = 30;
constexpr qint64 Ms = 1000000;
struct Scenario {
    const char *name;
    int jitter, loss, reverseLoss, burst = 1, height = 720;
};
constexpr Scenario Cases[] = {
    {"clean", 0, 0, 0}, {"forward", 12, 30, 0}, {"three", 12, 30, 30},
    {"burst", 12, 30, 30, 4}, {"one", 12, 10, 10}, {"hd", 12, 30, 30, 1, 1080},
    {"jitter", 18, 0, 0}, {"hdclean", 0, 0, 0, 1, 1080},
    {"hdone", 12, 10, 10, 1, 1080}, {"hdburst", 12, 30, 30, 4, 1080},
    {"hdslow", 12, 30, 30, 1, 1080}
};

// Each group has a drag, a key pair, a wheel step and a final Release.
wire::Message operation(int n)
{
    using I = wire::Input;
    const auto x = quint16(500 + 547 * n), y = quint16(62000 - 451 * n);
    const auto key = quint8('A' + n / 8);
    switch (n % 8) {
    case 0: case 2: return {Type::Input, I(I::Move, 0, x, y).encode()};
    case 1: return {Type::Input, I(I::Down, 1, x, y).encode()};
    case 3: return {Type::Input, I(I::Up, 1, x, y).encode()};
    case 4: return {Type::Input, I(I::KeyDown, key).encode()};
    case 5: return {Type::Input, I(I::KeyUp, key).encode()};
    case 6: return {Type::Input, I(I::Wheel, 0, x, y, n / 8 % 2 ? -120 : 120).encode()};
    default: return {Type::Release, {}};
    }
}

double percentile(Times samples, int p = 95)
{
    if (samples.isEmpty()) return -1;
    std::sort(samples.begin(), samples.end());
    return double(samples[(samples.size() * p - 1) / 100]) / Ms;
}

bool sendTls(QSslSocket *socket, Type type, const QByteArray &payload = {})
{
    const auto packed = wire::pack(type, payload);
    return !packed.isEmpty() && socket->write(packed) == packed.size();
}

void printDirection(const LossLink::Stats &s)
{
    for (auto value : {s.bytes, s.datagrams, s.data, s.retries, s.dropped, s.overflow,
                       s.control, s.controlAcks, s.controlBytes, s.controlDrops, s.maxLateUs})
        std::printf(",%lld", value);
}

bool run(const Scenario &s, quint32 seed, Clip clip, bool waitForPicture)
{
    const QHostAddress loop(QHostAddress::LocalHost);
    PunchServer server;
    LossLink link;
    if (!server.bind(loop, 0) || !link.setup(server.port())) return false;
    const auto secret = relay::nonce(), pin = lan::normalizeCode(lan::newCode());
    server.allow(secret);
    Punch host, viewer;
    QSslSocket *a = nullptr, *b = nullptr;
#ifndef CONTROL_BASELINE
    ControlChannel hc, vc;
#ifdef HAVE_VIDEO_CHANNEL
    VideoChannel output, input;
    const auto mode = qgetenv("SR_BENCH_VIDEO");
    const bool video = mode == "split" || mode == "fec";
#else
    constexpr bool video = false;
#endif
#endif
    const bool hd = s.height == 1080;
    sr::session::StreamControl flow;
    flow.reset({s.height, Fps, hd ? 4000 : 1800}, false);
    QElapsedTimer clock;
    // Drive the impairment model and both workloads from the same 1 ms
    // high-resolution clock. Background Win32 timers can slip to 15.6 ms.
    struct Timer {
        HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                TIMER_MODIFY_STATE | SYNCHRONIZE);
        ~Timer() { if (handle) CloseHandle(handle); }
    } timer;
    if (!timer.handle) return false;
    QWinEventNotifier pulse(timer.handle);
    pulse.setEnabled(false);
    QByteArray up, down;
    Times tx, rx, delays, gaps, issued, inputDelay, keys, mouse, late;
    QList<int> nextFrame;
    int acks = 0, releases = 0, unexpected = 0, fallbacks = 0;
    bool ok = true, done = false;
    QEventLoop events;
    std::unique_ptr<FeedbackMarker> marker;
    QList<int> marks;
    Times visible, decodedAt;
    bool encoding = false;
    if (clip.isEmpty()) {
        if (!hd) return false;
        marker = std::make_unique<FeedbackMarker>(&events);
        if (!marker->valid()) return false;
    }
    const auto fail = [&] { ok = false; events.quit(); };
    const auto invalid = [&] { ++unexpected; fail(); };
    const auto pending = [&] {
#ifdef CONTROL_BASELINE
        return 0;
#else
        return vc.pending();
#endif
    };
    const auto receive = [&](const wire::Message &m) {
        const auto now = clock.nsecsElapsed();
        const int n = int(inputDelay.size());
        if (n >= issued.size()) return invalid();
        const auto expected = operation(n);
        if (m.type != expected.type || m.payload != expected.payload) return invalid();
        const auto delay = now - issued[n];
        if (m.type == Type::Release) ++releases;
        else {
            const auto event = wire::Input::decode(m.payload);
            if (!event) return invalid();
            const bool key = event->action == wire::Input::KeyDown || event->action == wire::Input::KeyUp;
            (key ? keys : mouse).append(delay);
#if !defined(FEEDBACK_BASELINE) && !defined(CONTROL_BASELINE)
            flow.noteInput(now / Ms);
#endif
        }
        inputDelay.append(delay);
        nextFrame.append(int(tx.size())); // first frame not yet sent by the host
    };
#ifndef CONTROL_BASELINE
    QObject::connect(&hc, &ControlChannel::received, &events, receive);
    QObject::connect(&hc, &ControlChannel::expired, &events, fail);
    QObject::connect(&vc, &ControlChannel::fallback, &events, [&](const QByteArray &bytes) {
        ++fallbacks;
        if (!sendTls(b, Type::ControlFallback, bytes)) fail();
    });
    QObject::connect(&hc, &ControlChannel::fallback, &events, [&](const QByteArray &bytes) {
        if (!sendTls(a, Type::ControlFallback, bytes)) fail();
    });
#endif
    const auto acknowledge = [&] {
#ifdef HAVE_VIDEO_CHANNEL
        if (video) input.decoded();
#endif
        if (!sendTls(b, Type::FrameAck)) fail();
    };
    const auto retire = [&] {
        if (acks >= rx.size() || !flow.ack(clock.elapsed())) return invalid();
        ++acks;
    };
    const auto receiveFrame = [&](const QByteArray &payload) {
        const int n = int(rx.size());
        if (n >= tx.size() || payload != clip[n]) return invalid();
        const auto now = clock.nsecsElapsed();
        if (n) gaps.append(now - rx.back());
        rx.append(now);
        delays.append(now - tx[n]);
        if (marker) {
            marker->decode(payload, [&, n](int count) {
                if (count != marks[n] || decodedAt.size() != n) return invalid();
                const auto end = clock.nsecsElapsed();
                decodedAt.append(end);
                while (visible.size() < count) visible.append(end - issued[visible.size()]);
                acknowledge();
            });
        } else acknowledge();
    };
#ifdef HAVE_VIDEO_CHANNEL
    QObject::connect(&output, &VideoChannel::acknowledged, &events, retire);
    QObject::connect(&input, &VideoChannel::frameReady, &events, receiveFrame);
    QObject::connect(&output, &VideoChannel::reliable, &events, [&](Type type, const QByteArray &data) {
        if (!sendTls(a, type, data)) fail();
    });
    QObject::connect(&input, &VideoChannel::reliable, &events, [&](Type type, const QByteArray &data) {
        if (!sendTls(b, type, data)) fail();
    });
#endif
    const auto start = [&] {
        if (clock.isValid() || !a || !b || !a->isEncrypted() || !b->isEncrypted()) return;
        if (!lan::verified(*a) || !lan::verified(*b)) return fail();
#ifndef CONTROL_BASELINE
        // Provision after TLS verification. Production key negotiation and
        // startup latency are outside the timed steady-state comparison.
        const auto key = ControlChannel::newKey();
        if (!hc.start(&host, true, key) || !vc.start(&viewer, false, key)) return fail();
#endif
#ifdef HAVE_VIDEO_CHANNEL
        if (video) {
            const auto secret = VideoDatagram::newKey();
            if (!lan::supportsVideoChannel(*a) || !lan::supportsVideoChannel(*b)
                || !output.start(&host, true, secret, mode == "fec")
                || !input.start(&viewer, false, secret)) return fail();
        }
#endif
        const bool slow = QByteArrayView(s.name) == "hdslow";
        link.begin(slow ? 4500 : hd ? 8000 : 4000, hd && !slow ? 1200 : 768, slow ? 120 : hd ? 100 : 80,
                   s.jitter, s.loss, s.burst, 0, seed, s.reverseLoss, true);
        clock.start();
        LARGE_INTEGER due{};
        due.QuadPart = -10000;
        if (!SetWaitableTimer(timer.handle, &due, 1, nullptr, nullptr, FALSE)) return fail();
        pulse.setEnabled(true);
    };
    QObject::connect(&host, &Punch::failed, &events, fail);
    QObject::connect(&viewer, &Punch::failed, &events, fail);
    QObject::connect(&host, &Punch::ready, &events, [&](QSslSocket *socket) {
        a = socket;
        if (!lan::configure(a, pin, true, video)) return fail();
        QObject::connect(a, &QSslSocket::encrypted, &events, start);
        QObject::connect(a, &QSslSocket::readyRead, &events, [&] {
            up += a->readAll();
            while (ok) {
                wire::Message m{};
                const auto result = wire::take(up, m);
                if (result == wire::Result::NeedMore) return;
                if (result != wire::Result::Ready) return invalid();
                if (m.type == Type::FrameAck) {
#ifdef HAVE_VIDEO_CHANNEL
                    if (video) {
                        if (!output.receive(m.type, m.payload)) return invalid();
                    } else
#endif
                    retire();
                }
#ifdef HAVE_VIDEO_CHANNEL
                else if (video && m.type == Type::VideoRepair) {
                    if (!output.receive(m.type, m.payload)) return invalid();
                }
#endif
#ifdef CONTROL_BASELINE
                else receive(m);
#else
                else if (m.type == Type::ControlFallback) hc.receiveFallback(m.payload);
                else return invalid();
#endif
            }
        });
        a->startServerEncryption();
    });
    QObject::connect(&viewer, &Punch::ready, &events, [&](QSslSocket *socket) {
        b = socket;
        if (!lan::configure(b, pin, false, video)) return fail();
        QObject::connect(b, &QSslSocket::encrypted, &events, start);
        QObject::connect(b, &QSslSocket::readyRead, &events, [&] {
            down += b->readAll();
            while (ok) {
                wire::Message m{};
                const auto result = wire::take(down, m);
                if (result == wire::Result::NeedMore) return;
                if (result != wire::Result::Ready) return invalid();
#ifndef CONTROL_BASELINE
                if (m.type == Type::ControlFallback) {
                    vc.receiveFallback(m.payload);
                    continue;
                }
#endif
#ifdef HAVE_VIDEO_CHANNEL
                if (video) {
                    if (!input.receive(m.type, m.payload)) return invalid();
                    continue;
                }
#endif
                if (m.type != Type::Frame) return invalid();
                receiveFrame(m.payload);
            }
        });
        b->startClientEncryption();
    });
    // Absolute 25 Hz deadlines, independent of the video window or ACKs.
    const auto issueInputs = [&] {
        if (waitForPicture && decodedAt.isEmpty()) return;
        const qint64 epoch = waitForPicture ? decodedAt.front() : 0;
        while (ok && issued.size() < Inputs) {
            const auto due = epoch + (issued.size() + 1) * 40 * Ms;
            if (clock.nsecsElapsed() < due) return;
            const auto m = operation(int(issued.size()));
            issued.append(clock.nsecsElapsed());
            late.append(issued.back() - due);
#ifdef CONTROL_BASELINE
            if (!sendTls(b, m.type, m.payload)) return fail();
#else
            if (!vc.send(m.type, m.payload)) return fail();
#endif
        }
    };
    const auto sendFrame = [&] {
        const auto n = tx.size();
        if (clip[n].isEmpty() || !flow.push(clock.elapsed(), int(clip[n].size()), false)) return fail();
        tx.append(clock.nsecsElapsed());
#ifdef HAVE_VIDEO_CHANNEL
        if (video) {
            if (!output.sendFrame(clip[n], flow.current().bitrateKbps)) fail();
            return;
        }
#endif
        if (!sendTls(a, Type::Frame, clip[n])) fail();
    };
    QObject::connect(&pulse, &QWinEventNotifier::activated, &events, [&] {
        link.dispatchDue();
        if (done || !ok) return;
        issueInputs();
        if (!ok) return;
        const auto now = clock.elapsed();
        if (acks == Frames && inputDelay.size() == Inputs && !pending()) {
            done = true;
            QTimer::singleShot(300, &events, &QEventLoop::quit);
            return;
        }
        if (flow.stalled(now)) return fail();
        const int n = int(tx.size());
        auto queued = a->bytesToWrite();
#ifdef HAVE_VIDEO_CHANNEL
        if (video) queued += output.queuedBytes() + a->encryptedBytesToWrite();
#endif
        if (encoding || n == Frames || (n && now - tx.back() / Ms < 33)
            || !flow.ready(now, queued)) return;
        if (!marker) return sendFrame();
        encoding = true;
        marks.append(int(inputDelay.size()));
        marker->encode(n, marks.back(), [&](const QByteArray &data) {
            encoding = false;
            clip.append(data);
            sendFrame();
        });
    });
    QTimer::singleShot(60000, &events, fail);
    host.start(loop, link.port(0), secret, true);
    viewer.start(loop, link.port(1), secret, false);
    if (ok) events.exec();

    // Proxy only: first *newly transmitted* complete frame after ordered
    // delivery. Only the marker mode also measures a decoded pixel change.
    Times proxy, admission, delivery, warm;
    for (int i = 0; i < nextFrame.size(); ++i) {
        const int frame = nextFrame[i];
        if (frame >= rx.size()) continue;
        proxy.append(rx[frame] - issued[i]);
        admission.append(tx[frame] - (issued[i] + inputDelay[i]));
        delivery.append(rx[frame] - tx[frame]);
        if (issued[i] >= (waitForPicture ? decodedAt.front() : 0) + 1500 * Ms) warm.append(proxy.back());
    }
    if (qEnvironmentVariableIsSet("SR_FEEDBACK_TRACE")) {
        for (int i = 0; i < rx.size(); ++i)
            std::fprintf(stderr, "%s,%u,%d,%d,%.3f,%.3f,%.3f,%.3f\n", s.name, seed, i,
                int(clip[i].size()), double(tx[i])/Ms, double(rx[i])/Ms, double(delays[i])/Ms,
                i ? double(gaps[i-1])/Ms : 0.);
    }
    if (marker && qEnvironmentVariableIsSet("SR_FEEDBACK_TRACE")) {
        for (int i = 0; i < visible.size(); ++i)
            std::fprintf(stderr, "input,%s,%u,%d,%.3f,%.3f,%.3f\n", s.name, seed, i,
                         double(issued[i])/Ms, double(inputDelay[i])/Ms, double(visible[i])/Ms);
    }
    const auto slow = [&](int ms) {
        return int(std::count_if(gaps.begin(), gaps.end(), [ms](auto t) { return t > ms * Ms; }));
    };
    const auto &x = link.stats[0], &y = link.stats[1];
    const int unmatched = unexpected + Inputs - int(inputDelay.size()) + Frames - int(rx.size()) + Frames - acks;
    const bool success = ok && done && !unmatched && !pending() && up.isEmpty() && down.isEmpty()
        && !x.sendErrors && !y.sendErrors
        && (!marker || (decodedAt.size() == Frames && visible.size() == Inputs));
    std::printf("%s,%u,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%.3f,"
                "%.3f,%.3f,%.3f,%.3f,%d,%d,%lld,%lld",
        s.name, seed, int(success), s.height, int(rx.size()), acks, int(issued.size()), int(inputDelay.size()),
        unmatched, int(pending()), int(keys.size()), int(mouse.size()), releases, fallbacks,
        percentile(inputDelay, 50), percentile(inputDelay), percentile(inputDelay, 100),
        percentile(keys), percentile(mouse), percentile(late, 100), int(proxy.size()), percentile(proxy),
        rx.isEmpty() ? 0. : 1e9 * rx.size() / rx.back(), percentile(delays), percentile(gaps), percentile(gaps, 100),
        slow(150), slow(250), x.bytes + y.bytes, x.sendErrors + y.sendErrors);
    printDirection(x);
    printDirection(y);
    std::printf(",%.3f,%.3f,%.3f,%.3f,%d,%.3f", rx.isEmpty() ? -1. : double(rx.first())/Ms,
                percentile(admission), percentile(delivery), percentile(proxy, 50),
                int(warm.size()), percentile(warm));
    if (marker) {
        Times intervals;
        for (int i = 1; i < decodedAt.size(); ++i) intervals.append(decodedAt[i] - decodedAt[i-1]);
        std::printf(",%d,%.3f,%.3f,%.3f,%d,%.3f,%.3f", int(visible.size()), percentile(visible, 50),
                    percentile(visible), percentile(visible, 100), int(decodedAt.size()),
                    decodedAt.isEmpty() ? 0. : 1e9 * decodedAt.size() / decodedAt.back(), percentile(intervals));
    }
#ifdef HAVE_VIDEO_CHANNEL
    if (video) {
        const auto &o = output.stats(), &i = input.stats();
        std::printf(",%lld,%lld,%lld,%lld,%lld,%lld,%lld", o.data, o.parity, o.parityBytes,
                    i.recovered, i.requests, o.retransmits, o.backups);
    }
#endif
    std::putchar('\n');
    std::fflush(stdout);
    return success;
}
}

int main(int argc, char **argv)
{
    const bool waitForPicture = argc > 1 && QByteArrayView(argv[1]) == "marker-ready";
    const bool marker = waitForPicture || (argc > 1 && QByteArrayView(argv[1]) == "marker");
    std::unique_ptr<QCoreApplication> app;
    if (marker) app = std::make_unique<QGuiApplication>(argc, argv);
    else app = std::make_unique<QCoreApplication>(argc, argv);
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    const auto args = app->arguments();
    if (args.size() < 4 || !lan::initTls()) return 2;
    bool valid = false;
    const auto seed = args[2].toUInt(&valid);
    if (!valid) return 2;
    Clip clips[2];
    if (!marker) {
        QFile file(args[1]);
        if (!file.open(QIODevice::ReadOnly) || file.size() > 32 * 1024 * 1024) return 2;
        QDataStream in(&file);
        for (auto &clip : clips) for (int i = 0; i < Frames; ++i) {
            QByteArray data;
            in >> data;
            if (in.status() != QDataStream::Ok || data.isEmpty() || data.size() > wire::MaxJpeg) return 2;
            clip.append(std::move(data));
        }
        if (!in.atEnd()) return 2;
    }
    std::printf("scenario,seed,ok,height,frames,acks,issued,received,unmatched,pending,keys,mouse,releases,"
                "fallbacks,input_p50,input_p95,input_max,key_p95,mouse_p95,late_max,proxy_n,proxy_p95,"
                "fps,delay_p95,gap_p95,gap_max,over150,over250,wire_bytes,send_errors");
    for (auto prefix : {"host", "viewer"})
        for (auto field : {"bytes", "datagrams", "data", "retries", "dropped", "overflow", "control",
                           "control_acks", "control_bytes", "control_drops", "max_late_us"})
            std::printf(",%s_%s", prefix, field);
    std::printf(",first_ms,admit_p95,post_tx_p95,proxy_p50,warm_n,warm_p95");
    if (marker)
        std::printf(",visible_n,visible_p50,visible_p95,visible_max,decoded,decoded_fps,decoded_gap_p95");
#ifdef HAVE_VIDEO_CHANNEL
    const auto mode = qgetenv("SR_BENCH_VIDEO");
    if (mode == "split" || mode == "fec")
        std::printf(",pieces,parity,parity_bytes,recovered,nacks,retransmits,backups");
#endif
    std::putchar('\n');
    bool ok = true;
    for (int i = 3; i < args.size(); ++i) {
        const auto it = std::find_if(std::begin(Cases), std::end(Cases),
            [&](const auto &s) { return args[i] == s.name; });
        if (it == std::end(Cases)) return 2;
        if (!run(*it, seed, clips[it->height == 1080], waitForPicture)) ok = false;
    }
    return ok ? 0 : 1;
}
