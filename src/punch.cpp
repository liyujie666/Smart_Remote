#include "punch.h"
#include "../transport/lan/punch_recovery.h"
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
constexpr int IdSize = 16, Header = 30, Tag = 16, Payload = Punch::MaxDatagramPayload;
constexpr int Window = 192, Buffer = 128 * 1024;
constexpr int DiscoveryMs = 4000, IdleMs = 10000;
enum Kind : char { Register = 'R', Endpoint = 'E', Probe = 'P', Echo = 'Q',
                   Data = 'D', Ack = 'A', Close = 'F', PrefixCapable = 'B', PrefixAck = 'C',
                   ControlToHost = 'I', ControlToViewer = 'J',
                   VideoToViewer = 'V', VideoToHost = 'W' };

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
    struct Segment : sr::lan::net::Recovery::Segment {
        QByteArray bytes;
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
    qint64 nextProbe = 0, lastPeer = 0;
    quint64 nextSend = 1, nextRead = 1, cumulative = 0;
    QMap<quint64, Segment> sending;
    QHash<quint64, QByteArray> received;
    sr::lan::net::Recovery recovery;
    bool peerCumulative = false;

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

    bool sendDatagram(Kind kind, const QByteArray &bytes)
    {
        if (stage != Running || localClosed || !peer.port || bytes.size() < 8 || bytes.size() > Payload)
            return false;
        const auto seq = qFromBigEndian<quint64>(bytes.constData());
        if (!seq) return false;
        const auto datagram = packet(id, key, host, kind, seq, bytes);
        return udp.writeDatagram(datagram, peer.ip, peer.port) == datagram.size();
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
        if (pulse.interval() != recovery.interval(now)) pulse.setInterval(recovery.interval(now));
        int budget = 16;
        bool oldest = true;
        for (auto &segment : sending) {
            if (now - segment.first >= IdleMs) return fail();
            const bool retry = recovery.retry(segment, now, oldest);
            oldest = false;
            if (!retry) continue;
            udp.writeDatagram(segment.bytes, peer.ip, peer.port);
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
                send(PrefixCapable);
                continue;
            }
            if (!peer.port || bool(bytes.at(20)) == host) continue;
            if (kind == VideoToViewer || kind == VideoToHost) {
                // No contribution to ordered-stream progress or liveness.
                if (stage == Running && !localClosed && seq && size >= 8 && size <= Payload
                    && kind == (host ? VideoToHost : VideoToViewer)
                    && seq == qFromBigEndian<quint64>(bytes.constData() + Header))
                    emit owner.videoDatagram(bytes.mid(Header, size));
                continue;
            }
            if (kind == ControlToHost || kind == ControlToViewer) {
                // Control datagrams bypass the ordered stream, its ACKs and liveness checks.
                if (stage == Running && !localClosed && seq && size > 0 && size <= Payload
                    && kind == (host ? ControlToHost : ControlToViewer))
                    emit owner.controlDatagram(bytes.mid(Header, size));
                continue;
            }
            if (kind == PrefixCapable && !seq && !size) {
                peerCumulative = true;
                continue;
            }
            if (kind == Data) {
                if (!size || !seq || seq >= nextRead + Window) continue;
            } else if (size) continue;
            else if (kind == Ack || kind == PrefixAck) {
                if (!seq) continue;
            } else if (seq || (kind != Probe && kind != Echo && kind != Close)) continue;
            const auto now = clock.elapsed();
            if (lastPeer && now - lastPeer >= 350) recovery.resumed(now);
            lastPeer = now;
            if (kind == Probe) send(Echo);
            else if (kind == Echo && stage == Discovering) {
                // The first capability packet may precede the other side's
                // endpoint discovery. Repeat once after bidirectional contact.
                send(PrefixCapable);
                openPipe();
            } else if (kind == Close) return remoteEnd();
            else if (kind == Ack || kind == PrefixAck) acknowledged(seq, kind == PrefixAck, now);
            else if (kind == Data) {
                if (seq >= nextRead && !received.contains(seq)) {
                    received.insert(seq, bytes.mid(Header, size));
                    while (received.contains(cumulative + 1)) ++cumulative;
                }
                // Never infer delivery across a gap. Peers that did not
                // announce the extension still receive one legacy ACK.
                if (peerCumulative && seq <= cumulative) send(PrefixAck, cumulative);
                else send(Ack, seq);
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
        // Closing a gap can confirm more bytes than the local pipe's soft
        // limit. Flush the bounded contiguous suffix before starting FIN.
        deliver();
        if (stage != Draining) return;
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
        while (!localClosed && (stage == Draining || (stage == Running && pipe->bytesToWrite() < Buffer))
               && received.contains(nextRead)) {
            const auto bytes = received.take(nextRead++);
            if (pipe->write(bytes) != bytes.size()) return fail();
        }
    }

    void transmit()
    {
        // Limit both unacknowledged bytes and sequence span. Otherwise a
        // missing segment could cause unbounded buffering at the receiver.
        while (stage == Running && pipe->bytesAvailable() && sending.size() < recovery.window()
               && (sending.isEmpty() || nextSend - sending.firstKey() < Window)) {
            const auto bytes = pipe->read(Payload);
            if (bytes.isEmpty()) return;
            const auto frame = packet(id, key, host, Data, nextSend, bytes);
            const auto now = clock.elapsed();
            auto &segment = sending[nextSend++];
            recovery.sent(segment, now, int(bytes.size()));
            segment.bytes = frame;
            udp.writeDatagram(frame, peer.ip, peer.port);
        }
        if (localClosed && sending.isEmpty()) fail();
    }

    void acknowledged(quint64 seq, bool prefix, qint64 now)
    {
        if (sending.empty() || seq < sending.firstKey() || seq >= nextSend) return;
        if (prefix) {
            // Even when seq itself was selectively ACKed, the prefix may
            // now retire an earlier hole. Sample only once for this ACK.
            auto end = sending.upperBound(seq);
            recovery.ack(*std::prev(end), now);
            sending.erase(sending.begin(), end);
        } else {
            auto it = sending.find(seq);
            if (it == sending.end()) return;
            for (auto gap = sending.begin(); gap != it; ++gap)
                recovery.later(*gap, *it, now);
            recovery.ack(*it, now);
            sending.erase(it);
            if (pulse.interval() > recovery.interval(now)) pulse.setInterval(recovery.interval(now));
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

bool Punch::sendControl(const QByteArray &bytes)
{
    return d->sendDatagram(d->host ? ControlToViewer : ControlToHost, bytes);
}

bool Punch::sendVideo(const QByteArray &bytes)
{
    return d->sendDatagram(d->host ? VideoToViewer : VideoToHost, bytes);
}

bool Punch::readyForVideo(bool host) const
{
    return d->stage == Impl::Running && !d->localClosed && d->peer.port && d->host == host;
}
