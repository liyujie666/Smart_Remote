#include "videochannel.h"
#include <sr/stream_control.h>
#include <QtEndian>

namespace {
using wire::Type;
constexpr int Window = sr::session::StreamControl::MaxFrames;
constexpr int Header = 12, MaxRequest = 32;
constexpr quint32 Parity = 1u << 31, Reliable = 1u << 30;
constexpr quint32 SizeMask = ~(Parity | Reliable);
constexpr int MaxDirect = 224 * 1024;
constexpr int Quantum = 1228, Burst = 6 * Quantum;
constexpr int PieceHeader = Header + 2 + 4;
static_assert(PieceHeader + vfec::Payload <= VideoDatagram::MaxPlain);

QByteArray number(quint64 id)
{
    QByteArray bytes(8, Qt::Uninitialized);
    qToBigEndian(id, bytes.data());
    return bytes;
}

bool validFormat(quint32 format)
{
    const auto size = format & SizeMask;
    if (!size || size > vfec::MaxSize) return false;
    if (format & Reliable) return !(format & Parity);
    return size <= MaxDirect && (!(format & Parity) || vfec::groups(int(size)));
}
}

VideoChannel::VideoChannel()
{
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &VideoChannel::tick);
    connect(&m_path, &VideoDatagram::received, this, &VideoChannel::datagram);
}

bool VideoChannel::start(Punch *transport, bool host, const QByteArray &key, bool fec)
{
    if (active() || !m_path.start(transport, host, key)) return false;
    m_active = true;
    m_host = host;
    m_fec = fec;
    m_fallbackUntil = 0;
    m_epoch = 0;
    m_acked = m_tlsAcks = m_decoded = 0;
    m_stats = {};
    m_index = 0;
    m_next = 1;
    m_lossUntil = m_last = 0;
    m_credit = Burst;
    m_clock.start();
    m_timer.setInterval(host ? 2 : 4);
    return true;
}

void VideoChannel::stop()
{
    m_active = false;
    m_timer.stop();
    m_path.stop();
    m_in.clear();
    m_early.clear();
    m_out.clear();
}

int VideoChannel::queuedBytes() const
{
    int bytes = 0;
    for (const auto &[id, f] : m_out)
        bytes += (f.total - f.next + int(f.urgent.size())) * vfec::width(int(f.bytes.size()));
    return bytes;
}

void VideoChannel::schedule()
{
    bool busy = m_host && queuedBytes() > 0;
    if (!m_host) {
        for (const auto &[id, f] : m_in)
            if ((id <= m_index || (m_index && f.epoch == m_epoch))
                && !(f.format & Reliable) && !f.requested
                && !f.assembly.complete() && f.backup.isEmpty()) busy = true;
    }
    if (!busy || !active()) m_timer.stop();
    else if (!m_timer.isActive()) m_timer.start();
}

bool VideoChannel::sendFrame(const QByteArray &frame, int kbps)
{
    if (!active() || !m_host || frame.isEmpty() || frame.size() > vfec::MaxSize
        || m_out.size() >= Window || m_index == UINT64_MAX) return false;
    const auto id = ++m_index;
    const int size = int(frame.size());
    // Large outliers stay on the congestion-controlled TLS stream. Never
    // blast a multi-megabyte JPEG into a constrained UDP path.
    kbps = std::clamp(kbps, 400, 100000);
    m_kbps = std::min(40000, kbps * 2);
    const bool direct = m_clock.elapsed() >= m_fallbackUntil && size <= MaxDirect && size * 8 / m_kbps <= 450;
    // The first full picture is particularly costly to repair and there
    // is no prior feedback. Protect it once, then follow actual loss.
    const bool protect = (id == 1 && size >= 48 * 1024) || m_clock.elapsed() < m_lossUntil;
    const int checks = direct && m_fec && protect ? vfec::groups(size) : 0;
    const quint32 format = quint32(size) | (!direct ? Reliable : checks ? Parity : 0u);
    QByteArray header = number(id);
    header.resize(Header);
    qToBigEndian(format, header.data() + 8);
    auto &out = m_out[id];
    out.header = header;
    out.header.resize(PieceHeader);
    // Keep the original epoch even for a repair sent after a lock.
    qToBigEndian(m_epoch, out.header.data() + Header + 2);
    out.bytes = frame;
    if (direct) {
        out.total = vfec::count(size) + checks;
        out.repaired.fill(-1000, vfec::count(size));
    }
    emit reliable(Type::VideoIndex, header);
    if (!active()) return false;
    if (!direct) backup(id);
    else tick();
    return active();
}

void VideoChannel::ack()
{
    if (m_out.empty()) return;
    ++m_acked;
    m_out.erase(m_out.begin());
    schedule();
}

// Send a cumulative decode watermark alongside the reliable ACK. It
// may overtake a missing TLS packet, never a decoder or desktop barrier.
void VideoChannel::decoded(bool sendWatermark)
{
    if (!active() || m_host || m_decoded >= m_next - 1) return;
    ++m_decoded;
    // A failed HEVC picture is retired on TLS after VideoFallback. A
    // datagram could overtake that request and reopen input prematurely.
    if (sendWatermark) m_path.send(number(m_decoded) + 'A');
}

void VideoChannel::confirm(quint64 through)
{
    while (active() && m_acked < through && !m_out.empty()) {
        ack();
        emit acknowledged();
    }
}

bool VideoChannel::stalled() const
{
    if (m_host || !active() || m_next > m_index) return false;
    return m_clock.elapsed() - m_in.at(m_next).first > sr::session::LivenessMs;
}

void VideoChannel::sendPiece(Out &out, int index, bool retry)
{
    const int n = vfec::count(int(out.bytes.size()));
    auto bytes = out.header;
    qToBigEndian(quint16(index), bytes.data() + Header);
    if (index < n) {
        bytes.append(vfec::slice(out.bytes, index));
        if (retry) ++m_stats.retransmits;
        else ++m_stats.data;
    } else {
        bytes.append(vfec::parity(out.bytes, index - n));
        ++m_stats.parity;
        m_stats.parityBytes += bytes.size() - PieceHeader;
    }
    // A full UDP socket is handled just like a lost packet. The TLS index
    // guarantees detection even if every shard of this picture disappears.
    m_path.send(bytes);
    m_credit -= bytes.size() + 100;
}

void VideoChannel::backup(quint64 id)
{
    auto it = m_out.find(id);
    if (it == m_out.end() || it->second.backed) return;
    // Once TLS owns the complete picture there can be no more UDP repairs.
    // Keep only the ordered ACK slot. The signal may synchronously stop us.
    const auto payload = number(id) + it->second.bytes;
    it->second = {};
    it->second.backed = true;
    ++m_stats.backups;
    emit reliable(Type::VideoBackup, payload);
}

void VideoChannel::datagram(const QByteArray &bytes)
{
    if (!active() || bytes.size() < 8) return;
    const quint64 id = qFromBigEndian<quint64>(bytes.constData());
    const auto now = m_clock.elapsed();
    if (m_host) {
        if (bytes.size() == 9 && bytes.at(8) == 'A') {
            if (id <= m_index) confirm(id);
            return;
        }
        auto it = m_out.find(id);
        if (it == m_out.end() || it->second.backed || bytes.size() % 2
            || bytes.size() > 8 + 2 * MaxRequest) return;
        auto &out = it->second;
        // Empty list reports a recovered erasure. Stop spending parity on
        // a clean path after a short observation period.
        m_lossUntil = now + 1800;
        for (int i = 8; i < bytes.size(); i += 2) {
            const auto index = qFromBigEndian<quint16>(bytes.constData() + i);
            if (index >= out.next || index >= out.repaired.size()
                || now - out.repaired[index] < 80 || out.urgent.contains(index)) continue;
            out.repaired[index] = now;
            out.urgent.append(index);
        }
        if (!out.urgent.isEmpty()) tick();
        return;
    }
    if (bytes.size() <= PieceHeader || id < m_next || id - m_next >= Window) return;
    const quint32 format = qFromBigEndian<quint32>(bytes.constData() + 8);
    if (!validFormat(format) || (format & Reliable)) return;
    auto &f = m_in[id];
    const auto epoch = qFromBigEndian<quint32>(bytes.constData() + Header + 2);
    if (f.highest >= 0 && epoch != f.epoch) return;
    f.epoch = epoch;
    if (!f.format) {
        f.format = format;
        f.first = now;
        f.assembly.init(int(format & SizeMask), format & Parity);
    }
    if (format != f.format || f.assembly.complete() || !f.backup.isEmpty()) return;
    const int index = qFromBigEndian<quint16>(bytes.constData() + Header);
    if (!f.assembly.put(index, bytes.mid(PieceHeader))) return;
    f.highest = std::max(f.highest, index);
    f.last = now;
    if (f.assembly.complete()) {
        if (const int recovered = f.assembly.recovered()) {
            m_stats.recovered += recovered;
            m_path.send(number(id));
        }
        drain();
    } else if (m_index && id > m_index && epoch == m_epoch && !m_timer.isActive()) {
        m_timer.start();
    }
}

bool VideoChannel::receive(Type type, const QByteArray &bytes)
{
    if (!active() || !sr::wire::validSize(type, bytes.size())) return false;
    if (m_host && type == Type::FrameAck) {
        if (m_tlsAcks >= m_index) return false;
        confirm(++m_tlsAcks);
        return true;
    }
    if (bytes.size() < 8) return false;
    const quint64 id = qFromBigEndian<quint64>(bytes.constData());
    if (!id) return false;
    if (m_host) {
        if (type != Type::VideoRepair || id > m_index) return false;
        if (m_out.contains(id)) {
            m_fallbackUntil = m_clock.elapsed() + 2500;
            backup(id);
        }
        return true;
    }
    if (type == Type::VideoIndex) {
        if (id != m_index + 1 || (id >= m_next && id - m_next >= Window)) return false;
        const auto format = qFromBigEndian<quint32>(bytes.constData() + 8);
        if (!validFormat(format)) return false;
        if (id < m_next) {
            const auto it = m_early.find(id);
            if (it == m_early.end() || it->second != format) return false;
            m_early.erase(it);
            m_index = id;
            drain();
            return true;
        }
        auto &f = m_in[id];
        if (f.format && f.format != format) return false;
        if (!f.format && !(format & Reliable))
            f.assembly.init(int(format & SizeMask), format & Parity);
        f.format = format;
        if (f.first < 0) f.last = f.first = m_clock.elapsed();
        m_index = id;
    } else if (type == Type::VideoBackup) {
        if (id < m_next) return true; // late fallback after repair or a desktop boundary
        if (id > m_index) return false;
        auto &f = m_in.at(id);
        if (bytes.size() - 8 != (f.format & SizeMask) || !f.backup.isEmpty()) return false;
        f.assembly = {};
        f.backup = bytes.mid(8);
    } else return false;
    drain();
    return true;
}

void VideoChannel::drain()
{
    // Grant and the first TLS index establish the epoch. Later complete
    // datagrams may pass a delayed index only in the same desktop epoch.
    // A post-lock picture must wait for the corresponding TLS boundary.
    while (active() && m_index && m_in.contains(m_next)) {
        const auto &f = m_in.at(m_next);
        const bool early = m_next > m_index;
        if (early && (f.epoch != m_epoch || m_early.size() >= Window)) break;
        auto bytes = f.backup.isEmpty() ? f.assembly.frame() : f.backup;
        if (bytes.isEmpty()) break;
        if (early) m_early.emplace(m_next, f.format);
        m_in.erase(m_next++);
        // The following TLS index can precede its first paced data packet.
        // Start tail detection after the preceding picture finishes.
        if (m_next <= m_index && m_in.at(m_next).highest < 0)
            m_in.at(m_next).last = m_in.at(m_next).first = m_clock.elapsed();
        emit frameReady(bytes);
    }
    schedule();
}

int VideoChannel::fence()
{
    ++m_epoch;
    int retired = 0;
    while (active() && !m_host && m_next <= m_index) {
        m_in.erase(m_next++);
        ++retired;
    }
    schedule();
    return retired;
}

void VideoChannel::tick()
{
    const auto now = m_clock.elapsed();
    if (m_host) {
        m_credit = std::min<qint64>(std::max(Burst, m_kbps / 2), m_credit + (now - m_last) * m_kbps / 8);
        m_last = now;
        for (auto &[id, out] : m_out) {
            while (!out.urgent.isEmpty() && m_credit > 0)
                sendPiece(out, out.urgent.takeFirst(), true);
            while (out.next < out.total && m_credit > 0)
                sendPiece(out, out.next++, false);
            if (m_credit <= 0) break;
        }
    } else {
        // A burst can take out the TLS index and several V packets at
        // once. Authenticated shards already give us their exact geometry.
        // NACK those holes immediately instead of waiting for TLS repair.
        for (auto id = m_next; active() && id - m_next < Window; ++id) {
            const auto it = m_in.find(id);
            if (it == m_in.end()) continue;
            auto &f = it->second;
            if (id > m_index && (!m_index || f.epoch != m_epoch)) continue;
            if ((f.format & Reliable) || f.requested || f.assembly.complete() || !f.backup.isEmpty()) continue;
            if (f.highest < 0 && id > m_next) continue;
            if (id <= m_index && (now - f.last >= 460 || now - f.first >= 1100)) {
                f.requested = true;
                emit reliable(Type::VideoRepair, number(id));
                continue;
            }
            // Give reorder and parity a short opportunity before NACK.
            // A repeated NACK can itself be lost. Bound its frequency and size.
            // Repeat a small request once before waiting a full RTT. A
            // duplicate can't solicit duplicate data within the sender guard.
            if (now - f.last < 16 || (f.asked >= 0 && now - f.asked < (f.repeated ? 115 : 28))) continue;
            auto request = number(id);
            for (int index : f.assembly.missing(MaxRequest)) {
                const int pos = int(request.size());
                request.resize(pos + 2);
                qToBigEndian(quint16(index), request.data() + pos);
            }
            ++m_stats.requests;
            f.repeated = f.asked >= 0 && !f.repeated;
            f.asked = now;
            m_path.send(request);
        }
    }
    schedule();
}
