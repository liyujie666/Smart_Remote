#include <sr/stream_control.h>
#include "displayqueue.h"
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
    int minHeight = 0, changes = 0, rateChanges = 0, p95 = 0;
    double fps = 0;
    struct Packet { int sent, ack; };
    QQueue<Packet> pending;

    Model() { control.reset({1080, 60, 12000}, true); }

    void run(const char *name, Link link, int seconds, int sourceFps = 60)
    {
        QList<int> delays, heights;
        const auto end = now + 1000 * seconds;
        changes = rateChanges = 0;
        while (now < end) {
            ++now;
            while (!pending.isEmpty() && pending.head().ack <= now) {
                delays.append(now - pending.dequeue().sent);
                QVERIFY(control.ack(now));
            }
            if (now % 1000 == 0) {
                const int previous = control.level();
                const int rate = control.current().bitrateKbps;
                control.sample(now, 0);
                if (control.level() != previous) ++changes;
                if (control.current().bitrateKbps != rate) ++rateChanges;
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

    void bandwidthIndependentOfPreset()
    {
        for (int target : {12000, 24000, 100000}) {
            Model m;
            m.control.reset({1080, 60, target}, true);
            const Link fast{std::max(30000, 2 * target), 115, 15};
            m.run("warm", fast, 10);
            m.run("sustained 4 Mbps", {4000, 115, 15}, 75);
            QVERIFY(std::abs(m.control.estimatedKbps() - 4000) <= 400);
            QVERIFY(m.control.current().bitrateKbps >= 3200);
            QVERIFY(m.control.current().bitrateKbps <= 4000);
            QCOMPARE(m.minHeight, 1080);
            QVERIFY(m.changes <= 2);
            QVERIFY(m.rateChanges <= 4);
            QVERIFY(m.fps > 40);
            m.run("sustained 1 Mbps", {1000, 115, 15}, 45);
            QVERIFY(std::abs(m.control.estimatedKbps() - 1000) <= 150);
            QVERIFY(m.control.current().bitrateKbps <= 1000);
            QVERIFY(m.minHeight >= 540);
            QVERIFY(m.fps > 17);
            m.run("restored", fast, 35);
            QVERIFY(m.control.current() == m.control.target());
            QCOMPARE(m.control.estimatedKbps(), 0);
        }
    }

    void oscillatingBandwidth()
    {
        Model m;
        m.run("warm", {30000, 115, 15}, 10);
        int rates = 0, levels = 0;
        for (int i = 0; i < 18; ++i) {
            m.run("alternating", {i % 2 ? 4800 : 3200, 115, 15}, 5);
            rates += m.rateChanges;
            levels += m.changes;
            QCOMPARE(m.minHeight, 1080);
        }
        QVERIFY(rates <= 5);
        QVERIFY(levels <= 2);
        m.run("restored", {30000, 115, 15}, 20);
        QCOMPARE(m.control.level(), 0);
    }

    void sustainedRecovery()
    {
        for (int delay : {10, 115}) {
            Model m;
            m.run("warm", {30000, delay, 15}, 10);
            m.run("constrained", {4000, delay, 15}, 75);
            m.run("severe", {1000, delay, 15}, 45);
            QVERIFY(m.control.current().bitrateKbps <= 1000);
            m.run("restored", {30000, delay, 15}, 10);
            QCOMPARE(m.control.current().bitrateKbps, 12000);
            QCOMPARE(m.control.estimatedKbps(), 0);
            QVERIFY(m.rateChanges <= 4);
        }
    }

    void briefRecovery()
    {
        Model m;
        m.run("warm", {30000, 115, 15}, 10);
        m.run("constrained", {4000, 115, 15}, 75);
        m.run("short improvement", {30000, 115, 15}, 4);
        QVERIFY(m.control.current().bitrateKbps > 4000);
        m.run("congested again", {4000, 115, 15}, 3);
        QVERIFY(m.control.current().bitrateKbps <= 4000);
        m.run("steady", {4000, 115, 15}, 55);
        QCOMPARE(m.rateChanges, 0);
        m.run("restored during cooldown", {30000, 115, 15}, 8);
        QCOMPARE(m.control.current().bitrateKbps, 12000);
    }

    void partialRecovery()
    {
        Model m;
        m.run("warm", {30000, 115, 15}, 10);
        m.run("constrained", {4000, 115, 15}, 75);
        m.run("partially restored", {6000, 115, 15}, 30);
        const int rate = m.control.current().bitrateKbps;
        QVERIFY(rate >= 4800 && rate <= 6000);
        QVERIFY(m.changes <= 2);
        QVERIFY(m.rateChanges <= 4);
        QVERIFY(m.p95 < 210);
    }

    void measuredLimitAndSparseRecovery()
    {
        Model m;
        m.run("warm", {30000, 115, 15}, 10);
        m.run("bottleneck", {4000, 115, 15}, 12);
        m.run("drain", {30000, 115, 15}, 1);
        auto &s = m.control;
        while (!m.pending.isEmpty()) QVERIFY(s.ack(m.pending.dequeue().ack));
        m.now += 1000;
        s.sample(m.now, 0);
        const auto limited = s.current();
        const int measured = s.estimatedKbps();
        QVERIFY(measured > 0);
        QVERIFY(limited.bitrateKbps < s.target().bitrateKbps);
        for (int i = 0; i < 90; ++i) {
            m.now += 1000;
            if (i % 2) {
                QVERIFY(s.push(m.now - 80, 50000, false, true));
                QVERIFY(s.ack(m.now));
            }
            s.sample(m.now, 0);
            QVERIFY(s.current() == limited);
            QCOMPARE(s.estimatedKbps(), measured);
        }
        // A sparse desktop should get bounded trials. One tiny picture
        // per second cannot prove either high capacity or congestion.
        for (int i = 0; i < 65; ++i) {
            m.now += 1000;
            QVERIFY(s.push(m.now - 80, 1000, false));
            QVERIFY(s.ack(m.now));
            s.sample(m.now, 0);
        }
        QVERIFY(s.current().bitrateKbps > limited.bitrateKbps);
        QVERIFY(s.current().bitrateKbps < s.target().bitrateKbps);
    }

    void shortFrameBurstsAreNotHeadroom()
    {
        Model m;
        m.run("warm", {30000, 115, 15}, 10);
        m.run("bottleneck", {4000, 115, 15}, 12);
        auto &s = m.control;
        while (!m.pending.isEmpty()) QVERIFY(s.ack(m.pending.dequeue().ack));
        m.now += 1000;
        s.sample(m.now, 0);
        const auto limited = s.current();
        // A token bucket can dispatch a pair of small frames in 5 ms after
        // an idle interval without sustaining that rate over a whole picture.
        for (int i = 0; i < 12; ++i) {
            for (int j = 0; j < 5; ++j) {
                const int sent = m.now + 200 * j;
                QVERIFY(s.push(sent, 5000, false));
                QVERIFY(s.push(sent + 5, 6000, false));
                QVERIFY(s.ack(sent + 138));
                QVERIFY(s.ack(sent + 143));
            }
            m.now += 1000;
            s.sample(m.now, 0);
            QVERIFY(s.current() == limited);
        }
    }

    void smallFrameRecovery()
    {
        Model m;
        m.run("warm", {30000, 5, 0}, 6);
        m.run("limited", {2000, 5, 0}, 14);
        auto &s = m.control;
        while (!m.pending.isEmpty()) QVERIFY(s.ack(m.pending.dequeue().ack));
        m.now += 1000;
        s.sample(m.now, 0);
        const auto constrained = s.current();
        QVERIFY(s.estimatedKbps() > 0);
        QCOMPARE(constrained.fps, 30);
        // Small pictures keep the lower delay quintile constant. None of
        // the larger pictures reach the old 1.5x frame-size threshold.
        auto feedback = [&](int ms) {
            for (int j = 0; j < 30; ++j) {
                const int sent = m.now + j * 33;
                const bool small = j % 3 == 0;
                QVERIFY(s.push(sent, small ? 1200 : 9000, false));
                QVERIFY(s.ack(sent + (small ? 3 : ms)));
            }
            m.now += 1000;
            s.sample(m.now, 0);
        };
        feedback(4);
        QCOMPARE(s.current(), constrained);
        feedback(32);
        QCOMPARE(s.current(), constrained);
        feedback(4);
        feedback(4);
        QVERIFY(s.current().bitrateKbps > constrained.bitrateKbps);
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

    void refinementAccounting()
    {
        StreamControl s;
        s.reset({1080, 60, 3000}, true);
        QVERIFY(s.push(0, 30000, true, true));
        QVERIFY(s.ready(10, 0)); // No JPEG pacing debt.
        QVERIFY(s.push(10, 4000, false));
        QVERIFY(s.ack(110));
        QCOMPARE(s.pendingCount(), 1);
        QCOMPARE(s.window(), 2); // No delay floor until a regular ACK.
        QVERIFY(s.ack(130));
        QCOMPARE(s.delay(), 120);
        const auto window = s.window();
        QVERIFY(window > 2);

        QVERIFY(s.push(150, 120000, false, true));
        QCOMPARE(s.pacingWait(150), 0);
        QVERIFY(!s.ready(151, 0)); // Still charged against the byte limit.
        QVERIFY(!s.stalled(150 + sr::session::LivenessMs));
        QVERIFY(s.stalled(151 + sr::session::LivenessMs));
        QVERIFY(s.ack(152 + sr::session::LivenessMs));
        QCOMPARE(s.pendingCount(), 0);
        QCOMPARE(s.window(), window);
        QVERIFY(s.ready(153 + sr::session::LivenessMs, 0));
    }

    void refinementDoesNotProbe()
    {
        StreamControl s;
        s.reset({1080, 60, 12000}, true);
        for (int i = 1; i <= 9; ++i) {
            const int now = 1000 * i;
            QVERIFY(s.push(now - 10, 8000, false, true));
            QVERIFY(s.ack(now));
            // Real socket pressure must still cause a downshift.
            s.sample(now, i <= 2 ? 200000 : 0);
            if (i >= 2) QCOMPARE(s.level(), 1);
        }
        // Normal feedback resumes the existing five-sample recovery.
        for (int i = 10; i <= 14; ++i) {
            const int now = 1000 * i;
            QVERIFY(s.push(now - 10, 8000, false));
            QVERIFY(s.ack(now));
            s.sample(now, 0);
        }
        QCOMPARE(s.level(), 0);
    }

    void orderedFrameGaps()
    {
        // 1080p45 scrolling text, 3.6 Mbps target, frames 45-134 of a
        // hardware encode. Keep the IDR in the middle to measure its gap.
        const QList<int> trace {
            11273, 3055, 7783, 2643, 2131, 4250, 11450, 10850, 9563, 4503,
            4815, 1182, 5169, 3159, 8220, 15507, 30097, 9168, 2577, 3627,
            2416, 1142, 4350, 11202, 11526, 12715, 10693, 6956, 2335, 3999,
            2565, 4496, 15231, 8209, 7324, 14110, 10622, 7945, 9465, 4072,
            2250, 1427, 10883, 9890, 8964, 368461, 8581, 3256, 2844, 3876,
            2819, 1262, 5319, 3549, 968, 4555, 5239, 2594, 2332, 3866,
            1937, 1188, 4644, 2828, 826, 4698, 5490, 4043, 3649, 4319,
            3361, 1312, 8895, 8870, 7731, 5381, 7598, 2915, 3484, 4824,
            3209, 1397, 5630, 3453, 1107, 8855, 16511, 3468, 5562, 5011
        };
        // Hypothetical peak budget. Spread the difference over the other
        // frames to isolate burst size from average bitrate.
        auto smoother = trace;
        const int extra = (trace[45] - 110000) / (trace.size() - 1);
        for (int &bytes : smoother) bytes += extra;
        smoother[45] -= extra * smoother.size();

        auto replay = [](const QList<int> &sizes, int &maxGap) {
            StreamControl s;
            s.reset({1080, 45, 3600}, true);
            constexpr int bytesPerMs = 4000 / 8;
            int sent = 0, queued = 0, lastArrival = 0;
            double next = 0;
            QQueue<int> acks;
            for (int now = 1; sent < sizes.size() || !acks.isEmpty(); ++now) {
                QVERIFY(now < 10000);
                queued = std::max(0, queued - bytesPerMs);
                while (!acks.isEmpty() && acks.head() <= now) {
                    acks.dequeue();
                    QVERIFY(s.ack(now));
                }
                if (now % 1000 == 0) s.sample(now, queued);
                if (sent == sizes.size() || now < next || !s.ready(now, queued)) continue;
                next = std::max(next, now - 0.99) + 1000.0 / s.current().fps;
                const int bytes = sizes[sent++];
                QVERIFY(s.push(now, bytes, false));
                queued += bytes;
                const int arrival = now + (queued + bytesPerMs - 1) / bytesPerMs;
                if (lastArrival) maxGap = std::max(maxGap, arrival - lastArrival);
                lastArrival = arrival;
                acks.enqueue(arrival + 115);
            }
            QCOMPARE(s.pendingCount(), 0);
            QCOMPARE(s.level(), 0); // One burst does not establish sustained congestion.
        };
        int original = 0, reduced = 0;
        replay(trace, original);
        replay(smoother, reduced);
        qInfo() << "4 Mbps max complete-frame gap ms, trace / redistributed" << original << reduced;
        QVERIFY(original >= 368461 * 8 / 4000);
        QVERIFY(reduced > 0 && reduced < original / 2);
    }

    void completedPictures()
    {
        codec::DisplayQueue queue;
        const QSize size(32, 16), resized(16, 16);
        const auto picture = [](QSize size, int id) {
            QImage image(size, QImage::Format_RGB32);
            image.fill(qRgb(id, 0, 0));
            return codec::DisplayFrame{image, {}, {}};
        };
        // Delay all GUI callbacks. A newer completed picture may supersede
        // one of the same size, but the first and last must remain available.
        QVERIFY(queue.skipSize(true, 0).isEmpty());
        const auto first = queue.complete(picture(size, 1), 0);
        const auto old = queue.complete(picture(size, 2), 1);
        const auto last = queue.complete(picture(size, 3), 2);
        QCOMPARE(qRed(first.claim().image.pixel(0, 0)), 1);
        QVERIFY(old.claim().isNull());
        QCOMPARE(qRed(last.claim().image.pixel(0, 0)), 3);
        QVERIFY(queue.skipSize(true, 3).isEmpty());
        queue.complete(picture(size, 4), 3);
        QCOMPARE(queue.skipSize(true, 4), size);
        const auto changed = queue.complete(picture(resized, 5), 4);
        const auto next = queue.complete(picture(resized, 6), 5);
        QCOMPARE(changed.claim().size(), resized);
        QVERIFY(!next.claim().isNull());
        queue = {}; // lock or session boundary invalidates replaceable pictures
        QVERIFY(next.claim().isNull());
        QVERIFY(queue.skipSize(true, 6).isEmpty());
    }

    void continuousDecodeBacklog()
    {
        codec::DisplayQueue queue;
        const codec::DisplayFrame frame{QImage(32, 16, QImage::Format_RGB32), {}, {}};
        const auto first = queue.complete(frame, 0);
        const auto ready = queue.complete(frame, 1);
        QCOMPARE(queue.skipSize(true, 2), frame.size());
        queue.complete({}, 2); // reference-only decode does not retire a completed frame
        QVERIFY(!ready.claim().isNull());
        QVERIFY(queue.skipSize(true, 3).isEmpty());
        for (int i = 3; i < 33; ++i) {
            const auto skip = queue.skipSize(true, i);
            QCOMPARE(skip.isEmpty(), i % 3 == 0);
            queue.complete(skip.isEmpty() ? frame : codec::DisplayFrame{}, i);
        }
        QVERIFY(!first.claim().isNull());
        queue.complete(frame, 33);
        QVERIFY(queue.skipSize(false, 34).isEmpty()); // no newer packet, even in a burst
        QCOMPARE(queue.skipSize(true, 48), frame.size());
        QVERIFY(queue.skipSize(true, 49).isEmpty()); // slow decoder: force progress by time
    }

    void isolatedSlowDecode()
    {
        StreamControl s;
        s.reset({1080, 45, 3600}, true);
        QVERIFY(s.push(0, 4000, false));
        QVERIFY(s.ack(120));
        s.sample(1000, 0);
        // The stream is otherwise idle. Hold one small frame across two
        // samples, as when the receiver temporarily stalls before its ACK.
        QVERIFY(s.push(1100, 4000, false));
        s.sample(2000, 0);
        s.sample(3000, 0);
        QVERIFY(!s.stalled(3000));
        QVERIFY(s.ack(3100));
        s.sample(4000, 0);
        QCOMPARE(s.level(), 0);
        QVERIFY(s.ready(4000, 0));
    }
};

QTEST_GUILESS_MAIN(StreamTests)
#include "stream_tests.moc"
