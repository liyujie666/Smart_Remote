#include "controlchannel.h"
#include "punch.h"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <QtEndian>
#include <algorithm>
#include <memory>
#include <utility>

namespace {
constexpr int Counter = 8, Tag = 16, Record = 8, MaxBatch = 64;
constexpr int HoldMs = 1200, KeepAliveMs = 240, MaxPending = 512;
const QByteArray Release(Record, '\0');

QByteArray number(quint64 value)
{
    QByteArray bytes(Counter, Qt::Uninitialized);
    qToBigEndian(value, bytes.data());
    return bytes;
}

// OpenSSL ChaCha20-Poly1305. The unique nonce is the sender's direction
// and packet number, independent of the (possibly repeated) event number.
// The receiver selects the direction, never the remote datagram.
QByteArray crypt(bool encrypt, const QByteArray &key, bool fromHost,
                 const QByteArray &counter, QByteArray data)
{
    using Context = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
    Context ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    const QByteArray iv = (fromHost ? "SRIH" : "SRIV") + counter;
    const int size = int(data.size()) - (encrypt ? 0 : Tag);
    if (!ctx || key.size() != 32 || iv.size() != 12 || size < Counter || size > 2 * Counter + Record * MaxBatch)
        return {};
    if (EVP_CipherInit_ex(ctx.get(), EVP_chacha20_poly1305(), nullptr,
            reinterpret_cast<const uchar *>(key.constData()),
            reinterpret_cast<const uchar *>(iv.constData()), encrypt) != 1) return {};
    if (!encrypt && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_TAG, Tag, data.data() + size) != 1)
        return {};
    int written = 0, last = 0;
    QByteArray out(size + Tag, Qt::Uninitialized);
    auto *dst = reinterpret_cast<uchar *>(out.data());
    if (EVP_CipherUpdate(ctx.get(), dst, &written, reinterpret_cast<const uchar *>(data.constData()), size) != 1
        || EVP_CipherFinal_ex(ctx.get(), dst + written, &last) != 1 || written + last != size) return {};
    if (encrypt) {
        if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_GET_TAG, Tag, out.data() + size) != 1) return {};
        return counter + out;
    }
    out.truncate(size);
    return out;
}
}

QByteArray ControlChannel::newKey()
{
    QByteArray key(32, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<uchar *>(key.data()), 32) != 1) return {};
    return key;
}

ControlChannel::ControlChannel()
{
    m_moveTimer.setSingleShot(true);
    m_moveTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_moveTimer, &QTimer::timeout, this, &ControlChannel::flushMove);
    m_timer.setInterval(20);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &ControlChannel::tick);
}

bool ControlChannel::start(Punch *transport, bool host, const QByteArray &key)
{
    if (!transport || key.size() != 32 || key == m_key) return false;
    stop();
    m_transport = transport;
    m_host = host;
    m_key = key;
    m_packet = m_latestPacket = 0;
    m_next = 1;
    m_lastRepair = m_lastFallback = -1000;
    m_lastLive = 0;
    m_resetting = false;
    m_clock.start();
    m_connection = connect(transport, &Punch::controlDatagram, this,
        [this](const QByteArray &bytes) { receive(bytes, false); });
    return true;
}

void ControlChannel::stop()
{
    disconnect(m_connection);
    m_timer.stop();
    m_moveTimer.stop();
    m_move.clear();
    m_lastMove = -1000;
    m_transport.clear();
    m_key.clear();
    m_held.clear();
    m_sent.clear();
}

void ControlChannel::schedule()
{
    if (m_sent.empty() && m_held.empty()) m_timer.stop();
    else if (!m_timer.isActive()) m_timer.start();
}

// A fixed-size ordered record is either an existing eight-byte SR/2 Input
// or all zeros for Release (zero is never a valid Input action).
void ControlChannel::track(const QByteArray &record)
{
    using Input = wire::Input;
    const int code = quint8(record.at(1));
    switch (quint8(record.at(0))) {
    case 0: m_held.clear(); break;
    case Input::Down: m_held.insert(code); break;
    case Input::Up: m_held.remove(code); break;
    // Match NativeInput's (VK, extended) identity. Main Enter and keypad
    // Enter, for example, can be held and released independently.
    case Input::KeyDown: m_held.insert(256 + code + (quint8(record.at(7)) << 8)); break;
    case Input::KeyUp: m_held.remove(256 + code + (quint8(record.at(7)) << 8)); break;
    default: break;
    }
}

bool ControlChannel::send(wire::Type type, QByteArrayView payload)
{
    if (!active() || m_host) return false;
    QByteArray record;
    if (type == wire::Type::Input && wire::Input::decode(payload)) record = payload.toByteArray();
    else if (type == wire::Type::Release && payload.empty()) record = Release;
    else return false;
    if (m_resetting) return true; // wait for a fresh TLS epoch, never replay a stale action
    const auto now = m_clock.elapsed();
    if (record.at(0) == wire::Input::Move) {
        // A high polling-rate mouse can consume the reverse path by itself.
        // Coalesce only adjacent moves *before* assigning event numbers.
        // A click, key, wheel or Release always flushes the last position.
        m_move = record;
        m_moveAt = now;
        const auto delay = m_lastMove + 9 - now;
        if (delay <= 0) flushMove();
        else if (!m_moveTimer.isActive()) m_moveTimer.start(int(delay));
    } else {
        flushMove();
        enqueue(record, now);
    }
    return true;
}

void ControlChannel::flushMove()
{
    if (m_move.isEmpty()) return;
    m_moveTimer.stop();
    auto record = std::exchange(m_move, {});
    m_lastMove = m_clock.elapsed();
    if (m_lastMove - m_moveAt < HoldMs) enqueue(record, m_moveAt);
}

void ControlChannel::enqueue(const QByteArray &record, qint64 now)
{
    if (!active() || m_resetting) return;
    if (outstanding() >= MaxPending) return expire();
    track(record);
    m_lastLive = now;
    m_sent.append({record, m_lastLive});
    ++m_next;
    // Carry a small contiguous history. A following mouse event can repair
    // a dropped key transition before an RTT elapses, including short bursts.
    const int count = std::min(5, outstanding());
    schedule();
    transmit(false, outstanding() - count, count);
}

void ControlChannel::transmit(bool reliable, int first, int count)
{
    const auto seq = m_resetting ? 0 : m_next - outstanding() + first;
    auto payload = number(seq);
    // The host starts its epoch before sending the key. Relative times avoid
    // depending on synchronized wall clocks. Retries preserve the original age.
    if (!m_host) payload += number(count ? m_sent.at(first).sent : m_clock.elapsed());
    for (int i = 0; i < count; ++i) payload += m_sent.at(first + i).record;
    if (!active() || !++m_packet) return;
    const auto packet = crypt(true, m_key, m_host, number(m_packet), payload);
    if (packet.isEmpty()) return;
    if (reliable || !m_transport || !m_transport->sendControl(packet)) emit fallback(packet);
}

void ControlChannel::receive(const QByteArray &bytes, bool reliable)
{
    if (!active() || m_resetting || bytes.size() < Counter * 2 + Tag ||
        bytes.size() > Counter * 3 + Tag + MaxBatch * Record) return;
    const auto packet = qFromBigEndian<quint64>(bytes.constData());
    if (!packet) return;
    const auto body = crypt(false, m_key, !m_host, bytes.left(Counter), bytes.mid(Counter));
    if (body.isEmpty() || body.size() % Record) return;
    const auto first = qFromBigEndian<quint64>(body.constData());
    const int header = m_host ? 2 * Counter : Counter;
    if (body.size() < header) return;
    const int count = int((body.size() - header) / Record);
    if (!m_host) {
        // ACK carries the next event needed, never an arbitrary selective ACK.
        if (count || first > m_next || first <= m_next - outstanding()) return;
        m_sent.remove(0, qsizetype(first - (m_next - outstanding())));
        schedule();
        return;
    }
    const auto now = m_clock.elapsed();
    if ((!m_held.empty() && now - m_lastLive >= HoldMs) || (!first && !count && reliable))
        return expire();
    if (!first || first > m_next || first > UINT64_MAX - count) return;
    const auto end = first + count;
    const auto sent = qFromBigEndian<quint64>(body.constData() + Counter);
    // A delayed fallback can otherwise inject an old click after a blackout,
    // even if the host had no held inputs and its watchdog was asleep.
    if (now >= HoldMs && sent <= quint64(now - HoldMs)) {
        if (end > m_next) return expire();
        if (!count) return; // delayed heartbeat cannot extend a held key
    }
    if (packet > m_latestPacket) {
        m_latestPacket = packet;
        // A replay or a retry of an older press cannot keep a key held.
        if (end > m_next || (!count && first == m_next)) m_lastLive = now;
    }
    const auto epoch = m_key;
    while (m_next < end) {
        const auto record = body.mid(header + qsizetype(m_next - first) * Record, Record);
        if (record != Release && !wire::Input::decode(record)) return expire();
        track(record);
        ++m_next;
        if (record == Release) emit received({wire::Type::Release, {}});
        else emit received({wire::Type::Input, record});
        if (m_key != epoch) return; // a synchronous handler ended the share or changed desktops
    }
    schedule();
    // A peer that could not get through via UDP must also get its ACK via TLS.
    transmit(reliable, 0, 0);
}

void ControlChannel::expire()
{
    if (m_host) {
        stop();
        emit expired();
    } else {
        m_resetting = true;
        m_moveTimer.stop();
        m_move.clear();
        m_sent.clear();
        m_held.clear();
        m_timer.stop();
        transmit(true, 0, 0); // authenticated release + epoch reset request
    }
}

void ControlChannel::tick()
{
    const auto now = m_clock.elapsed();
    if (m_host) {
        if (!m_held.empty() && now - m_lastLive >= HoldMs) expire();
        return;
    }
    if (m_sent.empty()) {
        if (!m_held.empty() && now - m_lastLive >= KeepAliveMs) {
            m_lastLive = now;
            transmit(false, 0, 0);
        }
        return;
    }
    const auto age = now - m_sent.front().sent;
    if (age >= HoldMs) return expire();
    const int count = std::min(MaxBatch, outstanding());
    if (age >= 320 && now - m_lastFallback >= 200) {
        m_lastFallback = now;
        transmit(true, 0, count);
    } else if (age >= 120 && now - m_lastRepair >= 100) {
        m_lastRepair = now;
        transmit(false, 0, count);
    }
}
