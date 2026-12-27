#include <sr/stream_control.h>
#include <QtTest>
#include <QQueue>
#include <algorithm>
#include <cmath>

using sr::session::StreamControl;

namespace {
// A serial bottleneck followed by a variable return delay. The TLS byte stream
// delivers ACKs in order. No wall clock, display, network or codec is involved.
struct Link {
    int kbps;
    int delay;
    int jitter;
};

struct Model {
    StreamControl control;
    int now = 0;
    double nextCapture = 0, wireFree = 0;
    int minHeight = 0, changes = 0, p95 = 0;
    double fps = 0;
    struct Packet { int sent, ack; };
    QQueue<Packet> pending;

    Model() { control.reset({1080, 60, 12000}, true); }

    void run(const char *name, Link link, int seconds, int sourceFps = 60)
    {
        QList<int> delays, heights;
        const auto end = now + 1000 * seconds;
        changes = 0;
        while (now < end) {
            ++now;
            while (!pending.isEmpty() && pending.head().ack <= now) {
                delays.append(now - pending.dequeue().sent);
                QVERIFY(control.ack(now));
            }
            if (now % 1000 == 0) {
                const int previous = control.level();
                control.sample(now, 0);
                if (control.level() != previous) ++changes;
                heights.append(control.current().height);
            }
            if (now < nextCapture || !control.ready(now, 0)) continue;
            const auto settings = control.current();
            const auto period = 1000.0 / std::min(settings.fps, sourceFps);
            nextCapture = std::max(nextCapture, now - 0.99) + period;
            const int bytes = settings.bitrateKbps * 1000 / (8 * settings.fps);
            QVERIFY(control.push(now, bytes, false));
            wireFree = std::max(wireFree, double(now)) + 8.0 * bytes / link.kbps;
            const auto variation = link.jitter * std::abs(500 - now % 1000) / 500;
            int due = int(std::ceil(wireFree)) + link.delay + variation;
            if (!pending.isEmpty()) due = std::max(due, pending.last().ack);
            pending.enqueue({now, due});
        }
        std::sort(delays.begin(), delays.end());
        QVERIFY(!delays.isEmpty());
        minHeight = *std::min_element(heights.cbegin(), heights.cend());
        p95 = delays[delays.size() * 95 / 100];
        fps = double(delays.size()) / seconds;
        qInfo() << name << "ACK fps" << fps << "p95 ms" << p95 << "min/end height"
                << minHeight << heights.last() << "end kbps" << control.current().bitrateKbps
                << "changes" << changes;
    }
};
}

class StreamTests final : public QObject {
    Q_OBJECT
private slots:
    void relayJitter()
    {
        Model m;
        m.run("variable relay", {30000, 105, 110}, 30);
        QCOMPARE(m.changes, 0);
        QVERIFY(m.fps > 50);
        QCOMPARE(m.control.level(), 0);
    }

    void highBaseDelay()
    {
        Model m;
        m.run("stable high delay", {25000, 220, 15}, 25);
        QCOMPARE(m.changes, 0);
    }

    void slowSource()
    {
        Model m;
        m.run("3 fps source", {25000, 130, 100}, 20, 3);
        QCOMPARE(m.changes, 0);
    }

    void constrainedRelay()
    {
        Model m;
        m.run("warmup", {30000, 115, 15}, 6);
        m.run("4 Mbps", {4000, 115, 15}, 35);
        QVERIFY(m.control.current().bitrateKbps <= 6000);
        QCOMPARE(m.minHeight, 1080);
        QVERIFY(m.fps > 40);
        QVERIFY(m.p95 <= 250);
        QVERIFY(m.changes <= 6);
        m.run("restored", {30000, 115, 15}, 60);
        QCOMPARE(m.control.level(), 0);
    }

    void coldStartAndSevereLimit()
    {
        Model m;
        m.run("cold start 4 Mbps", {4000, 115, 15}, 25);
        QCOMPARE(m.minHeight, 1080);
        QVERIFY(m.control.current().bitrateKbps <= 6000);
        m.run("1 Mbps", {1000, 115, 15}, 30);
        QVERIFY(m.control.current().bitrateKbps <= 1000);
        QVERIFY(m.p95 <= 600);
        QVERIFY(m.minHeight >= 540);
        m.run("recovered", {30000, 115, 15}, 85);
        QCOMPARE(m.control.level(), 0);
    }

    void stepInDelay()
    {
        Model m;
        m.run("low delay", {30000, 35, 10}, 6);
        m.run("new route", {30000, 180, 10}, 35);
        QCOMPARE(m.minHeight, 1080);
        QCOMPARE(m.control.level(), 0);
    }

    void isolatedSpikeAndIntermittentRecovery()
    {
        StreamControl s;
        s.reset({1080, 60, 12000}, true);
        QVERIFY(s.push(0, 8000, false));
        QVERIFY(s.ack(125));
        s.sample(1000, 0);
        QVERIFY(s.push(1100, 8000, false));
        QVERIFY(s.push(1130, 8000, false));
        s.sample(2000, 0);
        QVERIFY(s.ack(2010));
        QVERIFY(s.ack(2011));
        s.sample(3000, 0);
        QCOMPARE(s.level(), 0);
        s.sample(4000, 200000);
        s.sample(5000, 200000);
        QCOMPARE(s.level(), 1);
        for (int i = 6; i <= 20; ++i) s.sample(1000 * i, 0);
        QCOMPARE(s.level(), 1);
        for (int i = 21; i <= 30; ++i) {
            if (i % 2) {
                QVERIFY(s.push(i * 1000 - 125, 8000, false));
                QVERIFY(s.ack(i * 1000));
            }
            s.sample(i * 1000, 0);
        }
        QCOMPARE(s.level(), 0);
    }

    void videoBurstAndAudioReserve()
    {
        StreamControl s;
        s.reset({1080, 30, 3000}, true);
        QVERIFY(s.push(0, 1000, false));
        QVERIFY(s.ack(135));
        QVERIFY(s.push(136, 120000, false)); // IDR
        QVERIFY(s.pacingWait(136) > 0);
        QVERIFY(s.pacingWait(136) <= 60);
        QVERIFY(s.ack(300));
        QVERIFY(s.ready(300, 0));
        QVERIFY(!s.ready(300, 18000));
        QVERIFY(s.audioQueueLimit() > 18000);
        s.reset({1080, 30, 3000}, false);
        QVERIFY(s.push(0, 1000, false));
        QVERIFY(s.ack(135));
        QVERIFY(s.push(136, 120000, false));
        QCOMPARE(s.pacingWait(136), 0);
    }
};

QTEST_GUILESS_MAIN(StreamTests)
#include "stream_tests.moc"
