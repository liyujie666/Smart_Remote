#include "audio.h"
#include "session.h"
#include <QtTest>
#include <algorithm>
#include <cstdio>

using namespace wire;

namespace {
struct Sample {
    QByteArray name;
    Result result;
    QByteArray bytes;
};

struct InputCase {
    const char *name;
    Input event;
    bool valid;
};

const InputCase inputCases[] = {
    {"move", {Input::Move, 0, 0, 65535}, true},
    {"down", {Input::Down, 1, 0x1234, 0xabcd}, true},
    {"up", {Input::Up, 3, 65535, 0}, true},
    {"wheel", {Input::Wheel, 0, 0x0102, 0x0304, -120}, true},
    {"wheelMin", {Input::Wheel, 0, 1, 2, -2400}, true},
    {"wheelMax", {Input::Wheel, 0, 1, 2, 2400}, true},
    {"keyDown", {Input::KeyDown, 8}, true},
    {"keyUp", {Input::KeyUp, 254, 0, 0, 1}, true},
    {"badAction", {Input::Action(7)}, false},
    {"badMove", {Input::Move, 1}, false},
    {"badButton", {Input::Down, 4}, false},
    {"badUp", {Input::Up, 0}, false},
    {"zeroWheel", {Input::Wheel}, false},
    {"lowWheel", {Input::Wheel, 0, 0, 0, -2401}, false},
    {"highWheel", {Input::Wheel, 0, 0, 0, 2401}, false},
    {"lowKey", {Input::KeyDown, 7}, false},
    {"highKey", {Input::KeyUp, 255}, false},
    {"badKeyPosition", {Input::KeyDown, 65, 0, 1}, false},
    {"badKeyFlag", {Input::KeyUp, 65, 0, 0, 2}, false}
};

// Wire framing and session authorization are different contracts. Some Ready
// samples intentionally carry fields that the receiving session must reject.
QList<Sample> samples()
{
    QList<Sample> rows;
    const auto packet = [&](QByteArray name, Type type, QByteArray data = {}) {
        rows.append({name, Result::Ready, pack(type, data)});
    };
    const auto raw = [&](QByteArray name, Result result, const char *hex) {
        rows.append({name, result, QByteArray::fromHex(hex)});
    };
    packet("grant.view", Type::Grant, QByteArray(1, 0));
    packet("grant.control", Type::Grant, QByteArray(1, 1));
    packet("grant.audio", Type::Grant, QByteArray(1, 2));
    packet("grant.both", Type::Grant, QByteArray(1, 3));
    packet("grant.badBits", Type::Grant, QByteArray(1, 4));
    packet("deny", Type::Deny);
    packet("frame.min", Type::Frame, "x");
    packet("frame.binary", Type::Frame, QByteArray("A\0B", 3));
    packet("frame.max", Type::Frame, QByteArray(4194304, 0));
    packet("ack", Type::FrameAck);
    for (const auto &c : inputCases)
        packet(QByteArray("input.") + c.name, Type::Input, c.event.encode());
    packet("release", Type::Release);
    packet("ping", Type::Ping);
    packet("pong", Type::Pong);
    packet("inputBlocked", Type::InputBlocked);
    packet("audio.silence", Type::Audio, audio::encode(audio::PcmBlock{}));
    packet("audio.badIndex", Type::Audio, QByteArray::fromHex("0000ff") + QByteArray(482, 0));
    packet("file.cancel", Type::File, QByteArray::fromHex("070102030405060708"));
    packet("file.chunkMax", Type::File, QByteArray::fromHex("030102030405060708") + QByteArray(16384, 0));
    packet("audioStopped", Type::AudioStopped);
    packet("limit.clear", Type::DisplayLimit, encodeDisplayLimit({}));
    packet("limit.min", Type::DisplayLimit, encodeDisplayLimit({64, 64}));
    packet("limit.720p", Type::DisplayLimit, encodeDisplayLimit({1280, 720}));
    packet("limit.max", Type::DisplayLimit, encodeDisplayLimit({16384, 16384}));
    packet("limit.halfZero", Type::DisplayLimit, QByteArray::fromHex("00000040"));
    packet("limit.tooSmall", Type::DisplayLimit, QByteArray::fromHex("003f0040"));
    packet("limit.tooLarge", Type::DisplayLimit, QByteArray::fromHex("00404001"));
    packet("desktop.mode", Type::DesktopMode, encodeDisplayLimit({1920, 1080}));
    packet("desktop.result", Type::DesktopResult, QByteArray::fromHex("078004380780043801"));
    packet("host.old", Type::HostVersion, QByteArray(1, 1) + "0.10.1");
    packet("host.new", Type::HostVersion, QByteArray(1, 1) + "0.11.0");
    packet("host.min", Type::HostVersion, QByteArray(1, 1) + "0.0.1");
    packet("host.max", Type::HostVersion, QByteArray(1, 1) + "65535.65535.65535");
    packet("update.min", Type::RequestUpdate, "1.0.0");
    packet("update.max", Type::RequestUpdate, "65535.65535.65535");
    packet("update.status", Type::UpdateStatus, QByteArray::fromHex("0132"));
    packet("restart.synthetic", Type::Restart, QByteArray(24, 'X'));
    packet("restart.ack", Type::RestartAck);

    raw("short.header", Result::NeedMore, "53520203000000");
    raw("short.grant", Result::NeedMore, "5352020100000001");
    raw("short.frame", Result::NeedMore, "53520203000000034100");
    raw("short.max", Result::NeedMore, "5352020300400000");
    raw("bad.magic", Result::Invalid, "0052020600000000");
    raw("bad.version", Result::Invalid, "5352010600000000");
    raw("bad.zeroType", Result::Invalid, "5352020000000000");
    raw("bad.unknown", Result::Invalid, "535202ff00000000");
    raw("bad.huge", Result::Invalid, "53520203ffffffff");

    // Exercise both sides of every length range with header-only packets.
    // Invalid lengths must fail before buffering the advertised payload.
    struct Bounds { const char *name; Type type; int low, high; };
    const Bounds sizes[] = {
        {"grant", Type::Grant, 1, 1}, {"deny", Type::Deny, 0, 0},
        {"frame", Type::Frame, 1, 4194304}, {"ack", Type::FrameAck, 0, 0},
        {"input", Type::Input, 8, 8}, {"release", Type::Release, 0, 0},
        {"ping", Type::Ping, 0, 0}, {"pong", Type::Pong, 0, 0},
        {"blocked", Type::InputBlocked, 0, 0}, {"audio", Type::Audio, 485, 485},
        {"file", Type::File, 9, 16393}, {"stopped", Type::AudioStopped, 0, 0},
        {"limit", Type::DisplayLimit, 4, 4}, {"mode", Type::DesktopMode, 4, 4},
        {"result", Type::DesktopResult, 9, 9}, {"host", Type::HostVersion, 6, 18},
        {"request", Type::RequestUpdate, 5, 17}, {"status", Type::UpdateStatus, 2, 2},
        {"restart", Type::Restart, 24, 24}, {"restartAck", Type::RestartAck, 0, 0}
    };
    for (const auto &b : sizes) {
        for (int n : {b.low - 1, b.high + 1}) {
            if (n < 0) continue;
            const auto name = QByteArray("size.") + b.name + (n < b.low ? ".low" : ".high");
            auto header = QByteArray("SR\2", 3) + char(b.type);
            header += QByteArray::fromHex(QByteArray::number(n, 16).rightJustified(8, '0'));
            rows.append({name, Result::Invalid, header});
        }
    }
    return rows;
}

QByteArray render(const Sample &s)
{
    auto data = s.bytes;
    // Long zero tails are stored as a decimal count, never as a hash.
    qsizetype end = data.size();
    while (end > 8 && data[end - 1] == 0) --end;
    const auto zeros = data.size() - end;
    auto line = s.name + ' ' + (s.result == Result::Ready ? "Ready" :
                               s.result == Result::Invalid ? "Invalid" : "NeedMore") + ' ';
    if (zeros > 32) return line + data.first(end).toHex() + ' ' + QByteArray::number(zeros);
    return line + data.toHex();
}

const auto vectors = samples();
const QByteArray heading = "# SR/2: name framing_result hex [trailing_zero_bytes]";
const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
}

class WireTests final : public QObject {
    Q_OBJECT
    QMap<QByteArray, QByteArray> packets;
private slots:
    void initTestCase()
    {
        QFile file(QStringLiteral(SR2_FIXTURE));
        QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
        QCOMPARE(file.readLine().chopped(1), heading);
        for (const auto &s : vectors) {
            const auto line = file.readLine().chopped(1);
            QCOMPARE(render(s), line);
            const auto columns = line.split(' ');
            QVERIFY(columns.size() == 3 || columns.size() == 4);
            QVERIFY(!packets.contains(s.name));
            auto bytes = QByteArray::fromHex(columns[2]);
            if (columns.size() == 4) bytes.append(QByteArray(columns[3].toInt(), 0));
            QCOMPARE(bytes, s.bytes);
            QVERIFY(!bytes.isEmpty());
            packets.insert(s.name, bytes);
        }
        QVERIFY(file.atEnd());
    }

    void framing_data()
    {
        QTest::addColumn<int>("index");
        for (int i = 0; i < vectors.size(); ++i) QTest::newRow(vectors[i].name.constData()) << i;
    }

    void framing()
    {
        QFETCH(int, index);
        const auto &s = vectors[index];
        const auto bytes = packets.value(s.name);
        Message msg{};
        // Every split for small frames, every header split and the final
        // payload boundary for large frames. NeedMore must consume nothing.
        const auto checkPrefix = [&](qsizetype n) {
            auto prefix = bytes.first(n);
            QCOMPARE(take(prefix, msg), Result::NeedMore);
            QCOMPARE(prefix, bytes.first(n));
        };
        for (qsizetype n = 0; n < std::min<qsizetype>(bytes.size(), 512); ++n)
            checkPrefix(n);
        if (bytes.size() > 512) {
            checkPrefix(bytes.size() / 2);
            checkPrefix(bytes.size() - 1);
        }
        auto buffer = bytes;
        QCOMPARE(take(buffer, msg), s.result);
        if (s.result != Result::Ready) {
            QCOMPARE(buffer, bytes);
            if (s.name.startsWith("size.")) {
                const auto length = bytes.last(4).toHex().toInt(nullptr, 16);
                QVERIFY(pack(Type(quint8(bytes[3])), QByteArray(length, 0)).isEmpty());
            }
            return;
        }
        QVERIFY(buffer.isEmpty());
        QCOMPARE(quint8(msg.type), quint8(bytes[3]));
        QCOMPARE(msg.payload, bytes.sliced(8));
        QCOMPARE(pack(msg.type, msg.payload), bytes);
    }

    void fields()
    {
        for (const auto &c : inputCases) {
            const auto payload = packets.value(QByteArray("input.") + c.name).sliced(8);
            const auto event = Input::decode(payload);
            QVERIFY2(event.has_value() == c.valid, c.name);
            if (event) QVERIFY2(*event == c.event, c.name);
        }
        for (const auto &key : packets.keys()) {
            if (!key.startsWith("limit.")) continue;
            const auto payload = packets.value(key).sliced(8);
            const auto size = decodeDisplayLimit(payload);
            if (key == "limit.halfZero" || key == "limit.tooSmall" || key == "limit.tooLarge") {
                QVERIFY(!size);
            } else {
                QVERIFY(size);
                QCOMPARE(encodeDisplayLimit(*size), payload);
            }
        }
        QVERIFY(decodeDisplayLimit(packets["limit.720p"].sliced(8)) == QSize(1280, 720));
        QVERIFY(decodeDisplayLimit(packets["limit.clear"].sliced(8)) == QSize());
        QVERIFY(audio::validPacket(packets["audio.silence"].sliced(8)));
        QVERIFY(!audio::validPacket(packets["audio.badIndex"].sliced(8)));
    }

    void segmentedStream()
    {
        QList<QByteArray> expected;
        QByteArray stream;
        for (const auto &s : vectors) {
            if (s.result != Result::Ready) continue;
            expected.append(packets.value(s.name));
            stream += expected.last();
        }
        // Consume the same buffer across chunk boundaries, including a split
        // inside the maximum frame followed immediately by more messages.
        QByteArray buffer;
        int next = 0;
        const int sizes[] = {1, 2, 5, 9, 127, 16384, 65536};
        qsizetype pos = 0;
        int step = 0;
        while (pos < stream.size()) {
            const auto n = std::min<qsizetype>(sizes[step++ % std::size(sizes)], stream.size() - pos);
            buffer.append(stream.constData() + pos, n);
            pos += n;
            while (!buffer.isEmpty()) {
                Message msg{};
                const auto before = buffer.size();
                const auto status = take(buffer, msg);
                if (status == Result::NeedMore) {
                    QCOMPARE(buffer.size(), before);
                    break;
                }
                QCOMPARE(status, Result::Ready);
                QVERIFY(next < expected.size());
                QCOMPARE(pack(msg.type, msg.payload), expected[next]);
                QCOMPARE(before - buffer.size(), expected[next].size());
                ++next;
            }
        }
        QVERIFY(buffer.isEmpty());
        QCOMPARE(next, expected.size());
    }

    void coalesced()
    {
        Message msg{};
        QByteArray buffer = packets["grant.control"] + packets["frame.binary"] + packets["short.frame"];
        QCOMPARE(take(buffer, msg), Result::Ready);
        QCOMPARE(msg.type, Type::Grant);
        QCOMPARE(take(buffer, msg), Result::Ready);
        QCOMPARE(msg.payload, QByteArray("A\0B", 3));
        QCOMPARE(take(buffer, msg), Result::NeedMore);
        QCOMPARE(buffer, packets["short.frame"]);
        buffer += 'B' + packets["bad.unknown"] + packets["ping"];
        QCOMPARE(take(buffer, msg), Result::Ready);
        QCOMPARE(msg.type, Type::Frame);
        QCOMPARE(take(buffer, msg), Result::Invalid);
        QCOMPARE(buffer, packets["bad.unknown"] + packets["ping"]);
    }

    void hostPolicy_data()
    {
        QTest::addColumn<int>("grant");
        QTest::addColumn<QByteArray>("name");
        for (int grant : {-1, 0, 1}) {
            const QList<QByteArray> blocked = grant == 1
                ? QList<QByteArray>{"input.badKeyFlag", "ack", "limit.halfZero", "bad.unknown", "size.frame.high"}
                : QList<QByteArray>{"input.down", "release", "desktop.mode", "update.min"};
            for (const auto &name : blocked) {
                const auto prefix = grant < 0 ? "waiting-" : grant ? "control-" : "view-";
                QTest::newRow((prefix + name).constData()) << grant << name;
            }
        }
    }

    void hostPolicy()
    {
        QFETCH(int, grant);
        QFETCH(QByteArray, name);
        QVERIFY(lan::initTls());
        Session host(loop, 0);
        host.host("127.0.0.1");
        QSignalSpy inputs(&host, &Session::inputReceived);
        QSignalSpy modes(&host, &Session::desktopModeRequested);
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        QSignalSpy releases(&host, &Session::releaseRequested);
        QSslSocket peer;
        QVERIFY(lan::configure(&peer, lan::normalizeCode(host.code()), false));
        peer.connectToHostEncrypted("127.0.0.1", host.listeningPort());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QTRY_VERIFY(lan::verified(peer));
        if (grant >= 0) {
            host.approve(grant == 1);
            QCOMPARE(host.state(), Session::Sharing);
        }
        // A valid input behind a rejected message must never be dispatched.
        const auto batch = packets.value(name) + packets["input.down"];
        QVERIFY(!packets.value(name).isEmpty());
        QCOMPARE(peer.write(batch), batch.size());
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(inputs.isEmpty() && modes.isEmpty() && acks.isEmpty());
        QCOMPARE(releases.size(), 1); // disconnect cleanup only
        QVERIFY(!host.controlAllowed());
    }

    void viewerPolicy_data()
    {
        QTest::addColumn<QByteArray>("sequence");
        QTest::addColumn<bool>("granted");
        QTest::newRow("frameBeforeGrant") << packets["frame.binary"] << false;
        QTest::newRow("reservedGrantBits") << packets["grant.badBits"] << false;
        QTest::newRow("secondGrant") << packets["grant.view"] + packets["grant.control"] << true;
        QTest::newRow("audioWithoutGrant") << packets["grant.view"] + packets["audio.silence"] << true;
        QTest::newRow("invalidAudio") << packets["grant.audio"] + packets["audio.badIndex"] << true;
    }

    void viewerPolicy()
    {
        QFETCH(QByteArray, sequence);
        QFETCH(bool, granted);
        QVERIFY(lan::initTls());
        Listener listener;
        QSslSocket server;
        const auto code = lan::newCode();
        listener.accept = [&](qintptr fd) {
            QVERIFY(server.setSocketDescriptor(fd));
            QVERIFY(lan::configure(&server, lan::normalizeCode(code), true));
            server.startServerEncryption();
        };
        QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
        Session viewer(loop, listener.serverPort());
        bool viewed = false, controlled = false;
        connect(&viewer, &Session::stateChanged, &viewer, [&] {
            viewed |= viewer.state() == Session::Viewing;
            controlled |= viewer.controlAllowed();
        });
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy audio(&viewer, &Session::audioReceived);
        viewer.join("127.0.0.1", code);
        QTRY_COMPARE(viewer.state(), Session::Waiting);
        QTRY_VERIFY(lan::verified(server));
        QCOMPARE(server.write(sequence), sequence.size());
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QCOMPARE(viewed, granted);
        QVERIFY(!controlled && frames.isEmpty() && audio.isEmpty());
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    if (app.arguments().contains("--dump")) {
        std::puts(heading.constData());
        for (const auto &s : vectors) std::puts(render(s).constData());
        return std::ferror(stdout) ? 1 : 0;
    }
    WireTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "wire_tests.moc"
