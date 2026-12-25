#include "punch.h"
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QHash>
#include <QMap>
#include <QMessageAuthenticationCode>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTimer>
#include <QUdpSocket>
#include <QtEndian>
#include <algorithm>

namespace {
// Header: magic, opaque session ID, role, type, sequence. HMAC also covers
// the header. A data packet fits in 1200 bytes before the IP/UDP headers.
constexpr int IdSize = 16, Header = 30, Tag = 16, Payload = 1152;
constexpr int Window = 192, Buffer = 128 * 1024;
constexpr int DiscoveryMs = 4000, IdleMs = 10000;
enum Kind : char { Register = 'R', Endpoint = 'E', Probe = 'P', Echo = 'Q',
                   Data = 'D', Ack = 'A', Close = 'F' };

struct Address {
    QHostAddress ip;
    quint16 port = 0;
    bool valid() const
    {
        return port && ip.protocol() == QAbstractSocket::IPv4Protocol
            && ip != QHostAddress::AnyIPv4 && ip != QHostAddress::Broadcast && !ip.isMulticast();
    }
    bool operator==(const Address &) const = default;
};

QByteArray mac(const QByteArray &bytes, const QByteArray &key)
{
    return QMessageAuthenticationCode::hash(bytes, key, QCryptographicHash::Sha256).left(Tag);
}

QByteArray idFor(const QByteArray &key)
{
    return mac("SmartRemote/punch/1/id", key);
}

QByteArray packet(const QByteArray &id, const QByteArray &key, bool host,
                  Kind kind, quint64 sequence = 0, const QByteArray &body = {})
{
    QByteArray out = "SRP1" + id;
    out.append(char(host)).append(char(kind)).resize(Header);
    qToBigEndian(sequence, out.data() + Header - 8);
    out += body;
    return out + mac(out, key);
}

bool authentic(const QByteArray &bytes, const QByteArray &key)
{
    if (bytes.size() < Header + Tag || bytes.size() > Header + Payload + Tag
        || !bytes.startsWith("SRP1") || quint8(bytes.at(20)) > 1) return false;
    const auto expected = mac(bytes.chopped(Tag), key);
    quint32 diff = 0;
    for (int i = 0; i < Tag; ++i)
        diff |= quint8(expected.at(i)) ^ quint8(bytes.at(bytes.size() - Tag + i));
    return !diff;
}
}

struct PunchServer::Impl final : QObject {
    struct Permit {
        QByteArray key;
        Address sides[2];
        QDeadlineTimer expires{30000};
    };
    QUdpSocket udp;
    QTimer sweep;
    QHash<QByteArray, Permit> permits;

    Impl()
    {
        udp.setProxy(QNetworkProxy::NoProxy);
        connect(&udp, &QUdpSocket::readyRead, this, &Impl::read);
        connect(&sweep, &QTimer::timeout, this, [this] {
            permits.removeIf([](auto it) { return it.value().expires.hasExpired(); });
        });
        sweep.start(1000);
    }

    void read()
    {
        for (int i = 0; i < 128 && udp.hasPendingDatagrams(); ++i) {
            const auto datagram = udp.receiveDatagram(Header + Tag + 1);
            const auto bytes = datagram.data();
            if (bytes.size() != Header + Tag || bytes.at(21) != Register) continue;
            const auto id = bytes.mid(4, IdSize);
            auto it = permits.find(id);
            if (it == permits.end() || it->expires.hasExpired() || !authentic(bytes, it->key)) continue;
            const bool host = bytes.at(20);
            const Address source{datagram.senderAddress(), quint16(datagram.senderPort())};
            auto &self = it->sides[host];
            const auto &peer = it->sides[!host];
            if (!source.valid() || source == peer || (self.port && self != source)) continue;
            self = source; // Pin each role to the first authenticated source.
            if (!peer.port) continue;
            QByteArray body(6, Qt::Uninitialized);
            qToBigEndian(peer.ip.toIPv4Address(), body.data());
            qToBigEndian(peer.port, body.data() + 4);
            udp.writeDatagram(packet(id, it->key, host, Endpoint, 0, body), source.ip, source.port);
        }
        if (udp.hasPendingDatagrams()) QTimer::singleShot(0, this, &Impl::read);
    }
};

PunchServer::PunchServer(QObject *parent) : QObject(parent), d(std::make_unique<Impl>()) {}
PunchServer::~PunchServer() = default;
bool PunchServer::bind(QHostAddress address, quint16 port)
{
    return d->udp.bind(address, port, QAbstractSocket::DontShareAddress);
}
quint16 PunchServer::port() const { return d->udp.localPort(); }
void PunchServer::allow(QByteArray key)
{
    if (key.size() != 32 || d->permits.size() >= 128 || d->permits.contains(idFor(key))) return;
    Impl::Permit permit;
    permit.key = key;
    d->permits.insert(idFor(key), permit);
}
void PunchServer::remove(QByteArray key) { d->permits.remove(idFor(key)); }

struct Punch::Impl final : QObject {
    enum Stage { New, Discovering, Linking, Running, Draining, Stopped } stage = New;
    struct Segment {
        QByteArray bytes;
        qint64 first, last;
        int timeouts = 0, laterAcks = 0;
        bool fastRetry = false;
        bool retried() const { return fastRetry || timeouts > 0; }
    };
    Punch &owner;
    QUdpSocket udp;
    QTcpServer listener;
    QSslSocket *app = nullptr;
    QTcpSocket *pipe = nullptr;
    QTimer pulse;
    QElapsedTimer clock;
    Address server, peer;
    QByteArray key, id;
    bool host = false, localClosed = false;
    qint64 nextProbe = 0, lastPeer = 0, lastCut = -1000;
    quint64 nextSend = 1, nextRead = 1;
    QMap<quint64, Segment> sending;
    QHash<quint64, QByteArray> received;
    int limit = 12, threshold = Window, credits = 0, rtt = 80;

    explicit Impl(Punch &p) : owner(p)
    {
        udp.setProxy(QNetworkProxy::NoProxy);
        listener.setProxy(QNetworkProxy::NoProxy);
        connect(&udp, &QUdpSocket::readyRead, this, &Impl::read);
        connect(&pulse, &QTimer::timeout, this, &Impl::tick);
        pulse.setTimerType(Qt::PreciseTimer);
    }

    ~Impl() override
    {
        if (pipe) pipe->disconnect(this);
        if (stage != Stopped && peer.port) send(Close);
    }

    void start(Address destination, const QByteArray &secret, bool isHost)
    {
        if (stage != New) return;
        stage = Discovering;
        if (secret.size() != 32 || !destination.valid()
            || !udp.bind(QHostAddress::AnyIPv4, 0, QAbstractSocket::DontShareAddress)) return fail();
        udp.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 2 * 1024 * 1024);
        udp.setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 2 * 1024 * 1024);
        server = destination;
        key = secret;
        id = idFor(key);
        host = isHost;
        clock.start();
        pulse.start(20);
        tick();
    }

    void fail()
    {
        if (stage == Stopped) return;
        if (peer.port) send(Close);
        stage = Stopped;
        pulse.stop();
        listener.close();
        udp.close();
        if (pipe) pipe->abort();
        emit owner.failed();
    }

    void send(Kind kind, quint64 seq = 0)
    {
        const auto &to = kind == Register ? server : peer;
        udp.writeDatagram(packet(id, key, host, kind, seq), to.ip, to.port);
    }

    void tick()
    {
        const auto now = clock.elapsed();
        if (stage == Stopped) return;
        if (stage != Running && now >= DiscoveryMs) return fail();
        if (now - lastPeer >= IdleMs) return fail();
        if (now >= nextProbe) {
            send(peer.port ? Probe : Register);
            nextProbe = now + (stage == Running ? 2000 : 120);
        }
        // Selective retransmission, bounded backoff and one congestion window
        // reduction per timeout interval, even if a whole burst was lost.
        const int timeout = std::clamp(2 * rtt + 20, 60, 1000);
        int budget = 16;
        for (auto &segment : sending) {
            if (now - segment.first >= IdleMs) return fail();
            // Three distinct later ACKs suggest a gap in the ordered stream.
            // Allow brief reordering and at most one early retry per segment.
            // Tail loss and lost retransmissions still use the normal timer.
            const bool early = !segment.retried() && segment.laterAcks >= 3 &&
                               now - segment.first >= std::max(10, rtt / 2);
            if (now - segment.last >= (timeout << std::min(3, segment.timeouts))) ++segment.timeouts;
            else if (early) segment.fastRetry = true;
            else continue;
            if (now - lastCut >= timeout) {
                threshold = limit = std::max(4, limit / 2);
                credits = 0;
                lastCut = now;
            }
            udp.writeDatagram(segment.bytes, peer.ip, peer.port);
            segment.last = now;
            if (!--budget) break;
        }
        transmit();
    }

    void read()
    {
        if (stage == Draining) return;
        for (int i = 0; i < 256 && stage != Stopped && udp.hasPendingDatagrams(); ++i) {
            const auto datagram = udp.receiveDatagram(Header + Payload + Tag + 1);
            const auto bytes = datagram.data();
            const Address source{datagram.senderAddress(), quint16(datagram.senderPort())};
            if ((source != server && source != peer) || bytes.mid(4, IdSize) != id
                || !authentic(bytes, key)) continue;
            const auto kind = Kind(bytes.at(21));
            const auto seq = qFromBigEndian<quint64>(bytes.constData() + Header - 8);
            const auto size = bytes.size() - Header - Tag;
            if (source == server) {
                if (kind != Endpoint || peer.port || size != 6 || bool(bytes.at(20)) != host) continue;
                const auto *body = bytes.constData() + Header;
                const Address found{QHostAddress(qFromBigEndian<quint32>(body)),
                                    qFromBigEndian<quint16>(body + 4)};
                if (!found.valid() || found == server) continue;
                peer = found;
                send(Probe);
                continue;
            }
            if (!peer.port || bool(bytes.at(20)) == host) continue;
            lastPeer = clock.elapsed();
            if (kind == Probe) send(Echo);
            else if (kind == Echo && stage == Discovering) openPipe();
            else if (kind == Close) return remoteEnd();
            else if (kind == Ack) acknowledged(seq);
            else if (kind == Data && size && seq && seq < nextRead + Window) {
                if (seq >= nextRead && !received.contains(seq))
                    received.insert(seq, bytes.mid(Header, size));
                send(Ack, seq); // Also acknowledge duplicates if an ACK was lost.
                deliver();
            }
        }
        if (stage != Stopped && udp.hasPendingDatagrams()) QTimer::singleShot(0, this, &Impl::read);
    }

    // Flush the last TLS records (e.g. a denial) before reporting a clean
    // close. Aborting the loopback socket immediately can discard those bytes.
    void remoteEnd()
    {
        if (stage != Running || localClosed) return fail();
        stage = Draining;
        pulse.stop();
        peer = {};
        udp.close();
        pipe->disconnectFromHost();
        QTimer::singleShot(250, this, &Impl::fail);
    }

    void localEnd()
    {
        if (stage != Running) return;
        localClosed = true;
        QTimer::singleShot(1000, this, &Impl::fail);
        transmit(); // Wait for the peer's ACKs before sending Close.
    }

    // Qt's TLS backend expects a TCP socket. A private ephemeral loopback pair
    // adapts the ordered byte stream without terminating TLS at the rendezvous.
    void openPipe()
    {
        stage = Linking;
        if (!listener.listen(QHostAddress::LocalHost, 0)) return fail();
        app = new QSslSocket(&owner);
        app->setProxy(QNetworkProxy::NoProxy);
        connect(&listener, &QTcpServer::newConnection, this, &Impl::link);
        connect(app, &QTcpSocket::connected, this, &Impl::link);
        app->connectToHost(QHostAddress::LocalHost, listener.serverPort());
    }

    void link()
    {
        if (stage != Linking || app->state() != QAbstractSocket::ConnectedState) return;
        while (auto *candidate = listener.nextPendingConnection()) {
            if (candidate->peerAddress() != app->localAddress() || candidate->peerPort() != app->localPort()) {
                candidate->abort();
                candidate->deleteLater();
                continue;
            }
            listener.close();
            pipe = candidate;
            pipe->setReadBufferSize(Buffer);
            pipe->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            app->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            connect(pipe, &QTcpSocket::readyRead, this, &Impl::transmit);
            connect(pipe, &QTcpSocket::bytesWritten, this, &Impl::deliver);
            connect(pipe, &QTcpSocket::disconnected, this, &Impl::localEnd);
            stage = Running;
            emit owner.ready(app);
            deliver();
            return;
        }
    }

    void deliver()
    {
        while (stage == Running && !localClosed && pipe->bytesToWrite() < Buffer && received.contains(nextRead)) {
            const auto bytes = received.take(nextRead++);
            if (pipe->write(bytes) != bytes.size()) return fail();
        }
    }

    void transmit()
    {
        // Limit both unacknowledged bytes and sequence span. Otherwise a
        // missing segment could cause unbounded buffering at the receiver.
        while (stage == Running && pipe->bytesAvailable() && sending.size() < limit
               && (sending.isEmpty() || nextSend - sending.firstKey() < Window)) {
            const auto bytes = pipe->read(Payload);
            if (bytes.isEmpty()) return;
            const auto frame = packet(id, key, host, Data, nextSend, bytes);
            const auto now = clock.elapsed();
            sending.insert(nextSend++, {frame, now, now});
            udp.writeDatagram(frame, peer.ip, peer.port);
        }
        if (localClosed && sending.isEmpty()) fail();
    }

    void acknowledged(quint64 seq)
    {
        auto it = sending.find(seq);
        if (it == sending.end()) return;
        // Only count a newly acknowledged packet once. Replayed/duplicate
        // ACKs don't trigger retries; the sequence span is bounded by Window.
        for (auto gap = sending.begin(); gap != it; ++gap)
            if (!gap->retried() && gap->laterAcks < 3) ++gap->laterAcks;
        if (!it->retried()) rtt = int((7 * rtt + clock.elapsed() - it->first + 4) / 8);
        sending.erase(it);
        if (limit < Window && (limit < threshold || ++credits >= limit)) {
            ++limit;
            credits = 0;
        }
        transmit();
    }
};

Punch::Punch(QObject *parent) : QObject(parent), d(std::make_unique<Impl>(*this)) {}
Punch::~Punch() = default;
void Punch::start(QHostAddress server, quint16 port, QByteArray key, bool host)
{
    d->start({server, port}, key, host);
}
