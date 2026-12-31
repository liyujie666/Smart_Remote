#include "lan_stream.h"
#include <sr/lan_viewer.h>
#include "lan.h"
#include "punch.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QTimer>
#include <QUdpSocket>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {
using namespace std::chrono_literals;
using sr::lan::Error;
using sr::lan::Stream;
using Clock = std::chrono::steady_clock;
constexpr char Loop[] = "127.0.0.1";
const QHostAddress Address(QHostAddress::LocalHost);

void check(bool success, int line)
{
    if (!success) {
        std::fprintf(stderr, "SRP1 interop failed at line %d\n", line);
        std::abort();
    }
}
#define CHECK(x) check((x), __LINE__)

std::span<const std::uint8_t> bytes(const QByteArray &value)
{
    return {reinterpret_cast<const std::uint8_t *>(value.constData()), size_t(value.size())};
}

// Simulate two NAT mappings on loopback. Only the published outside ports
// appear in the rendezvous exchange and as sources on the peer-to-peer path.
struct Network : QObject {
    QUdpSocket outside[2];
    quint16 inside[2]{};
    int data[2]{}, acks[2]{}, cumulative[2]{}, offers[2]{};
    QByteArray delayed[2];
    bool drop = false, impair = false, oneWay = false;

    explicit Network(quint16 server)
    {
        for (int i = 0; i < 2; ++i) {
            outside[i].setProxy(QNetworkProxy::NoProxy);
            CHECK(outside[i].bind(Address, 0));
            outside[i].setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 2 * 1024 * 1024);
            connect(&outside[i], &QUdpSocket::readyRead, this, [this, i, server] {
                while (outside[i].hasPendingDatagrams()) {
                    auto packet = outside[i].receiveDatagram();
                    if (drop) continue;
                    auto frame = packet.data();
                    const int from = packet.senderPort();
                    if (from == server) {
                        outside[i].writeDatagram(frame, Address, inside[i]);
                    } else if (from == inside[1 - i]) {
                        auto forward = [&](const QByteArray &bytes) {
                            outside[1 - i].writeDatagram(bytes, Address, inside[i]);
                        };
                        if (impair) {
                            // Drop the initial capability message on both paths.
                            // In one-way mode the host never learns viewer support.
                            if (frame[21] == 'B' && (++offers[i] == 1 || (oneWay && i == 0))) continue;
                            if (frame[21] == 'A' && ++acks[i] == 1) continue;
                            if (frame[21] == 'C' && ++cumulative[i] == 1) continue;
                            if (frame[21] == 'D') {
                                switch (++data[i]) {
                                case 1: continue; // lost first TLS segment
                                case 2: frame[30] ^= 1; break; // invalid tag
                                // Create a gap during the bulk transfer. Two later
                                // segments get selective ACKs, then a prefix covers
                                // both, including the deliberately lost first ACK.
                                case 410: delayed[i] = frame; continue;
                                case 412: forward(frame); forward(delayed[i]); break; // reorder and duplicate
                                }
                            }
                        }
                        forward(frame);
                    } else {
                        inside[i] = quint16(from);
                        outside[i].writeDatagram(frame, Address, server);
                    }
                }
            });
        }
    }
};

enum class Case { Direct, Impaired, OneWay, WrongSecret, Outage };

void exchange(Case mode)
{
    PunchServer server;
    CHECK(server.bind(Address, 0));
    Network network(server.port());
    network.oneWay = mode == Case::OneWay;
    network.impair = mode == Case::Impaired || network.oneWay;
    const bool viaNat = network.impair || mode == Case::Outage;
    // Direct uses both HEVC extensions. Exercise both legacy combinations
    // on the same SRP1 transport under packet loss and reordering.
    const bool hostHevc = mode == Case::Direct || mode == Case::Impaired;
    const bool viewerHevc = mode == Case::Direct || mode == Case::OneWay;
    const bool cursor = mode == Case::Direct || mode == Case::Impaired || mode == Case::OneWay;
    const auto viewerPort = viaNat ? network.outside[1].localPort() : server.port();
    const auto hostPort = viaNat ? network.outside[0].localPort() : server.port();
    QByteArray key(32, 'K'), secret(32, 'S');
    key[3] = secret[2] = 0;
    auto desktopKey = secret;
    if (mode == Case::WrongSecret) desktopKey[5] = 'X';
    server.allow(key);
    Punch host;
    QByteArray payload(mode == Case::Outage ? 1 : 2 * 1024 * 1024 + 311, Qt::Uninitialized);
    for (int i = 0; i < payload.size(); ++i) payload[i] = char((i * 13 + i / 117) & 255);
    QByteArray received;
    bool verified = false;
    QObject::connect(&host, &Punch::ready, &host, [&](QSslSocket *socket) {
        CHECK(lan::configure(socket, desktopKey, true, true, true, hostHevc));
        QObject::connect(socket, &QSslSocket::encrypted, &host, [&, socket] {
            CHECK(mode != Case::WrongSecret);
            CHECK(lan::verified(*socket) && lan::supportsDisplayLimit(*socket));
            CHECK(lan::supportsHevc(*socket) == (hostHevc && viewerHevc));
            CHECK(lan::supportsCursorShape(*socket) == cursor);
            CHECK(!lan::supportsClipboard(*socket) && !lan::supportsPeerUpdate(*socket));
            CHECK(lan::supportsText(*socket) && lan::supportsDesktopLock(*socket));
            CHECK(!lan::supportsDesktopMode(*socket) && !lan::supportsControlChannel(*socket));
            verified = true;
            server.remove(key); // The session no longer depends on the server.
        });
        QObject::connect(socket, &QSslSocket::readyRead, &host, [&, socket] {
            CHECK(verified);
            received += socket->readAll();
            if (received.size() < payload.size()) return;
            CHECK(received == payload);
            if (mode == Case::Outage) network.drop = true;
            else {
                CHECK(socket->write(payload) == payload.size());
                socket->disconnectFromHost();
            }
        });
        socket->startServerEncryption();
    });
    host.start(Address, hostPort, key, true);
    QEventLoop loop;
    QTimer::singleShot(15000, &loop, [] { CHECK(false); });
    std::thread viewer([&] {
        std::atomic_bool cancelled = false;
        Stream stream;
        stream.offerHevc(viewerHevc);
        stream.offerCursorShape(cursor);
        const auto status = stream.connectPunch(Loop, viewerPort, bytes(secret), bytes(key), cancelled);
        if (mode == Case::WrongSecret) {
            CHECK(status == Error::Tls && !stream.punchLost());
        } else {
            CHECK(status == Error::None && stream.displayLimit());
            CHECK(stream.hevc() == (hostHevc && viewerHevc));
            CHECK(stream.cursorShape() == cursor);
            CHECK(stream.textInput() && stream.desktopLock());
            auto data = bytes(payload);
            while (!data.empty()) {
                const int n = stream.write(data);
                CHECK(n >= 0);
                if (!n) stream.wait(8, true);
                else data = data.subspan(n);
            }
            QByteArray response;
            std::array<std::uint8_t, 2071> block{};
            const auto start = Clock::now();
            for (;;) {
                const int n = stream.read(block);
                if (n < 0) break;
                if (!n) stream.wait(8, false);
                else response.append(reinterpret_cast<const char *>(block.data()), n);
            }
            if (mode == Case::Outage) {
                CHECK(stream.punchLost() && response.isEmpty());
                CHECK(Clock::now() - start >= 4900ms && Clock::now() - start < 7s);
            } else CHECK(!stream.punchLost() && response == payload);
        }
        stream.close();
        QMetaObject::invokeMethod(&loop, &QEventLoop::quit, Qt::QueuedConnection);
    });
    loop.exec();
    viewer.join();
    CHECK(verified == (mode != Case::WrongSecret));
    if (network.impair) {
        for (int i = 0; i < 2; ++i) {
            CHECK(network.data[i] > 1000 && network.acks[i] > 0);
            if (network.oneWay && i == 1)
                CHECK(!network.cumulative[i] && network.acks[i] > 1000);
            else CHECK(network.cumulative[i] > 1000);
        }
    }
}

struct Events {
    std::atomic_int phase = 0, ended = -1;
    bool audioGranted;

    static void event(void *user, uint64_t, int32_t kind, int32_t value)
    {
        auto &e = *static_cast<Events *>(user);
        switch (kind) {
        case SR_ROUTE_READY: CHECK(e.phase++ == 0); break;
        case SR_WAITING: CHECK(e.phase++ == 1); break;
        case SR_VIEWING:
            CHECK(value == (SR_DISPLAY | (e.audioGranted ? SR_AUDIO : 0)));
            CHECK(e.phase++ == 2);
            break;
        case SR_AUDIO_STOPPED: CHECK(e.phase++ == 4); break;
        case SR_ENDED: e.ended = value; break;
        default: CHECK(false);
        }
    }
    static int32_t frame(void *, uint64_t, uint64_t, const uint8_t *, uint32_t)
    {
        CHECK(false);
        return 0;
    }
    static void audio(void *user, uint64_t, const int16_t *pcm, uint32_t samples)
    {
        auto &e = *static_cast<Events *>(user);
        CHECK(e.audioGranted && e.phase++ == 3 && samples == 960);
        for (uint32_t i = 0; i < samples; i += 2) CHECK(pcm[i] == 23 && pcm[i + 1] == -42);
    }
};

// Exercise the actual SDK entry point, commit gate, view-only grants,
// audio delivery and the terminal event used by Android's recovery policy.
void routed(int expectedEnd)
{
    PunchServer server;
    CHECK(server.bind(Address, 0));
    Network network(server.port());
    Punch host;
    const QByteArray key(32, 'U'), secret(32, 'V');
    server.allow(key);
    Events events;
    events.audioGranted = expectedEnd == SR_PUNCH_LOST;
    bool sent = false;
    QObject::connect(&host, &Punch::ready, &host, [&](QSslSocket *socket) {
        CHECK(lan::configure(socket, secret, true));
        QObject::connect(socket, &QSslSocket::encrypted, &host, [&, socket] {
            QByteArray msg = QByteArray::fromHex("5352020200000000"); // Deny
            if (expectedEnd != SR_DENIED) {
                msg = QByteArray::fromHex("5352020100000001"); // Grant
                msg.append(char(events.audioGranted ? 2 : 0));
                msg += QByteArray::fromHex("5352020a000001e5"); // Audio
                msg += QByteArray::fromHex("170000d6ff00") + QByteArray(479, 0);
                msg += QByteArray::fromHex("5352020c00000000"); // AudioStopped
            }
            CHECK(socket->write(msg) == msg.size());
            if (expectedEnd == SR_DENIED) socket->disconnectFromHost();
            sent = true;
        });
        socket->startServerEncryption();
    });
    host.start(Address, network.outside[0].localPort(), key, true);
    const sr_callbacks callbacks{sizeof(sr_callbacks), SR_LAN_ABI, &events, Events::event, Events::frame};
    auto *client = sr_create(&callbacks);
    CHECK(client);
    sr_set_audio_sink(client, Events::audio);
    const auto port = network.outside[1].localPort();
    CHECK(!sr_connect_punch(client, Loop, 9, port, bytes(secret).data(), 32, nullptr, 0));
    const auto id = sr_connect_punch(client, Loop, 9, port, bytes(secret).data(), 32, bytes(key).data(), 32);
    CHECK(id);
    QEventLoop loop;
    QTimer::singleShot(10000, &loop, [] { CHECK(false); });
    QTimer poll;
    bool scheduled = false;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (events.ended >= 0) return loop.quit();
        if (events.phase == 5) network.drop = true;
        if (!sent || !events.phase || scheduled) return;
        scheduled = true;
        sr_commit_route(client, id + 1);
        QTimer::singleShot(80, &loop, [&] {
            CHECK(events.phase == 1 && !sr_send_key(client, id, 1, 65, 0));
            sr_commit_route(client, id);
        });
    });
    poll.start(5);
    loop.exec();
    sr_destroy(client);
    CHECK(events.ended == expectedEnd);
    CHECK(events.phase == (expectedEnd == SR_DENIED ? 2 : events.audioGranted ? 5 : 3));
}

void deadlines()
{
    QUdpSocket blackhole;
    blackhole.setProxy(QNetworkProxy::NoProxy);
    CHECK(blackhole.bind(Address, 0));
    const auto port = blackhole.localPort();
    std::atomic_bool cancelled = false;
    Stream stream;
    std::array<std::uint8_t, 32> key{1}, secret{2};
    CHECK(stream.connectPunch("224.1.1.1", port, secret, key, cancelled) == Error::Invalid);
    CHECK(stream.connectPunch(Loop, 0, secret, key, cancelled) == Error::Invalid);
    CHECK(stream.connectPunch(Loop, port, secret, {}, cancelled) == Error::Invalid);
    CHECK(stream.connectPunch(Loop, port, {}, key, cancelled) == Error::Invalid);
    auto start = Clock::now();
    std::thread cancel([&] { std::this_thread::sleep_for(60ms); cancelled = true; });
    CHECK(stream.connectPunch(Loop, port, secret, key, cancelled) == Error::Cancelled);
    cancel.join();
    CHECK(Clock::now() - start < 1s);
    cancelled = false;
    start = Clock::now();
    CHECK(stream.connectPunch(Loop, port, secret, key, cancelled) == Error::Timeout);
    CHECK(Clock::now() - start >= 4s && Clock::now() - start < 5s);
    CHECK(!stream.punchLost());
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    CHECK(lan::initTls());
    exchange(Case::Direct);
    exchange(Case::Impaired);
    exchange(Case::OneWay);
    exchange(Case::WrongSecret);
    exchange(Case::Outage);
    routed(SR_DENIED);
    routed(SR_PROTOCOL); // audio without permission
    routed(SR_PUNCH_LOST);
    deadlines();
}
