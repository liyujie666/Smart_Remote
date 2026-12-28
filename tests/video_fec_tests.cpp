#include "videofec.h"
#include <QtTest>
#include <limits>

namespace {
QByteArray pattern(int bytes)
{
    QByteArray result(bytes, Qt::Uninitialized);
    auto *data = result.data();
    for (int i = 0; i < bytes; ++i) data[i] = char((i * 37 + i / 13 + i / 109) & 255);
    return result;
}
}

class VideoFecTests final : public QObject {
    Q_OBJECT
private slots:
    void layout()
    {
        using namespace vfec;
        QCOMPARE(count(1), 1);
        QCOMPARE(width(1), 1);
        QCOMPARE(count(Payload), 1);
        QCOMPARE(count(Payload + 1), 2);
        QCOMPARE(width(Payload + 1), 545);
        QCOMPARE(groups(6 * Payload), 0);
        QCOMPARE(groups(6 * Payload + 1), 1);
        QCOMPARE(groups(17 * Payload), 1);
        QCOMPARE(groups(17 * Payload + 1), 2);
        QCOMPARE(groups(28 * Payload), 3);
        const auto data = pattern(Payload + 1);
        QCOMPARE(slice(data, 0), data.left(545));
        QCOMPARE(slice(data, 1), data.mid(545));
        QVERIFY(slice(data, -1).isEmpty() && slice(data, 2).isEmpty());
        QVERIFY(parity(data, 0).isEmpty());

        // An independent known-answer check, including the short tail.
        QByteArray seven;
        for (int i = 0; i < 7; ++i) seven += QByteArray(Payload, char(1 << i));
        seven.chop(1);
        QCOMPARE(parity(seven, 0), QByteArray(Payload - 1, char(127)) + char(63));
        QVERIFY(parity(seven, -1).isEmpty() && parity(seven, 1).isEmpty());
    }

    void boundsAndReset()
    {
        using namespace vfec;
        Assembly a;
        QVERIFY(!a.complete() && !a.put(0, {}) && a.frame().isEmpty());
        const int bytes = 7 * Payload - 3;
        const auto data = pattern(bytes);
        QVERIFY(a.init(bytes, false));
        QVERIFY(!a.put(-1, slice(data, 0)) && !a.put(7, parity(data, 0)));
        QVERIFY(!a.put(0, {}) && !a.put(0, slice(data, 0).chopped(1)));
        QVERIFY(!a.put(6, slice(data, 0)));
        for (int i = 6; i >= 0; --i) {
            QVERIFY(a.put(i, slice(data, i)));
            QVERIFY(a.put(i, slice(data, i)));
        }
        QCOMPARE(a.frame(), data);
        QCOMPARE(a.recovered(), 0);
        for (int invalid : {-1, 0, MaxSize + 1, std::numeric_limits<int>::max()}) {
            QVERIFY(!a.init(invalid, true));
            QVERIFY(!a.complete() && a.frame().isEmpty() && a.missing(1).isEmpty());
            QVERIFY(!a.put(0, "x"));
        }
        QVERIFY(a.init(1, true));
        QVERIFY(a.put(0, "x"));
        QCOMPARE(a.frame(), QByteArray("x"));
    }

    void everySingleLoss()
    {
        using namespace vfec;
        const int bytes = 7 * Payload - 3;
        const auto data = pattern(bytes), check = parity(data, 0);
        Assembly a;
        for (int lost = 0; lost < 7; ++lost) {
            QVERIFY(a.init(bytes, true));
            QVERIFY(!a.put(8, check) && !a.put(7, check.chopped(1)));
            for (int i = 0; i < 7; ++i)
                if (i != lost) QVERIFY(a.put(i, slice(data, i)));
            QCOMPARE(a.missing(10), QList<int>{lost});
            QVERIFY(!a.complete() && a.frame().isEmpty());
            QCOMPARE(a.recovered(), 0);
            QVERIFY(a.put(7, check) && a.put(7, check));
            QVERIFY(a.put(lost, slice(data, lost))); // original arrives late
            QVERIFY(a.complete() && a.missing(1).isEmpty());
            QCOMPARE(a.recovered(), 1);
            QCOMPARE(a.frame(), data);
        }
    }

    void twoLossesInOneGroup()
    {
        using namespace vfec;
        const int bytes = 18 * Payload - 1;
        const auto data = pattern(bytes);
        Assembly a;
        QVERIFY(a.init(bytes, true));
        for (int i = 0; i < 18; ++i)
            if (i != 1 && i != 17) QVERIFY(a.put(i, slice(data, i)));
        QVERIFY(a.put(18, parity(data, 0)) && a.put(19, parity(data, 1)));
        QVERIFY(!a.complete() && a.frame().isEmpty());
        QVERIFY(a.missing(0).isEmpty() && a.missing(-1).isEmpty());
        QCOMPARE(a.missing(1), QList<int>{1});
        QCOMPARE(a.missing(9), QList<int>({1, 17}));
        QVERIFY(a.put(1, slice(data, 1)));
        QCOMPARE(a.recovered(), 1);
        QCOMPARE(a.frame(), data);
    }

    void interleavedBurst()
    {
        using namespace vfec;
        const auto data = pattern(MaxSize);
        const int n = count(MaxSize), stride = groups(MaxSize);
        Assembly a;
        QVERIFY(a.init(MaxSize, true));
        for (int g = stride - 1; g >= 0; --g)
            QVERIFY(a.put(n + g, parity(data, g)));
        // Lose the last contiguous burst, including the partial final packet.
        for (int i = n - stride - 1; i >= 0; --i)
            QVERIFY(a.put(i, slice(data, i)));
        QCOMPARE(a.recovered(), stride);
        QVERIFY(a.complete());
        QCOMPARE(a.frame(), data);
    }
};

QTEST_GUILESS_MAIN(VideoFecTests)
#include "video_fec_tests.moc"
