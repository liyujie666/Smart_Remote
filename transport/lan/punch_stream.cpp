#include "punch_stream.h"
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <algorithm>
#include <cstring>

namespace sr::lan::net {
namespace {
constexpr int IdleMs = 5000; // Detect outages before the host's 10 s watchdog.

std::int64_t milliseconds()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

bool same(const sockaddr_in &a, const sockaddr_in &b)
{
    return a.sin_port == b.sin_port && a.sin_addr.s_addr == b.sin_addr.s_addr;
}

bool valid(const sockaddr_in &address)
{
    const auto first = ntohl(address.sin_addr.s_addr) >> 24;
#ifndef SR_LAN_LOOPBACK_TEST
    if (first == 127) return false;
#endif
    return address.sin_port && first && first < 224;
}
}

PunchStream::~PunchStream()
{
    if (fd != Invalid) {
        if (peer.sin_port && failure != Error::Closed) packet('F');
        release(fd);
    }
    OPENSSL_cleanse(key.data(), key.size());
}

bool PunchStream::sign(const Byte *bytes, int n, Byte *tag)
{
    Byte digest[EVP_MAX_MD_SIZE];
    unsigned int size = 0;
    if (!HMAC(EVP_sha256(), key.data(), int(key.size()), bytes, n, digest, &size) || size < Tag) {
        failure = Error::Tls;
        return false;
    }
    std::memcpy(tag, digest, Tag);
    return true;
}

Error PunchStream::discover(const sockaddr_in &server, std::span<const Byte> secret,
                            const Deadline &deadline)
{
    if (secret.size() != key.size() || !valid(server)) return Error::Invalid;
    hub = server;
    std::copy(secret.begin(), secret.end(), key.begin());
    constexpr Byte label[] = "SmartRemote/punch/1/id";
    if (!sign(label, sizeof(label) - 1, id.data())) return failure;
#ifdef _WIN32
    fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == Invalid) return networkError(lastError());
    u_long nonblocking = 1;
    if (ioctlsocket(fd, FIONBIO, &nonblocking)) return networkError(lastError());
#else
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_UDP);
    if (fd == Invalid) return networkError(lastError());
#endif
    sockaddr_in local{};
    local.sin_family = AF_INET;
    if (::bind(fd, reinterpret_cast<const sockaddr *>(&local), sizeof(local)))
        return networkError(lastError());
    const int buffer = 2 * 1024 * 1024;
    for (int option : {SO_RCVBUF, SO_SNDBUF})
        setsockopt(fd, SOL_SOCKET, option, reinterpret_cast<const char *>(&buffer), sizeof(buffer));

    while (!linked && failure == Error::None) {
        if (auto error = deadline.check(); error != Error::None) return error;
        drain();
        if (!linked && failure == Error::None) wait(recovery.interval(milliseconds()));
    }
    return failure;
}

void PunchStream::wait(int ms)
{
    // A full send window waits for an ACK, not kernel writability.
    if (failure != Error::None) return;
    const auto now = milliseconds();
    const auto remaining = lastTick + recovery.interval(now) - now;
    if (remaining <= 0) return;
    if (ready(fd, std::min(ms, int(remaining)), false) < 0 && !blocked(lastError()))
        failure = networkError(lastError());
}

void PunchStream::sendFrame(const Byte *bytes, int n, const sockaddr_in &to)
{
    const int sent = sendto(fd, reinterpret_cast<const char *>(bytes), n, SendFlags,
                            reinterpret_cast<const sockaddr *>(&to), sizeof(to));
    // Backpressure acts like packet loss. The timer will resend data and probes.
    if (sent < 0 && !blocked(lastError())) failure = networkError(lastError());
}

void PunchStream::packet(char kind, Seq seq, int size)
{
    Frame control;
    auto &frame = kind == 'D' ? sending[seq % Window].frame : control;
    std::memcpy(frame.data(), "SRP1", 4);
    std::memcpy(frame.data() + 4, id.data(), id.size());
    frame[20] = 0; // viewer
    frame[21] = Byte(kind);
    for (int i = 0; i < 8; ++i) frame[Header - 1 - i] = Byte(seq >> (8 * i));
    if (size) std::memcpy(frame.data() + Header, queued.data() + head, size);
    if (sign(frame.data(), Header + size, frame.data() + Header + size))
        sendFrame(frame.data(), Header + size + Tag, kind == 'R' ? hub : peer);
}

void PunchStream::drain()
{
    // Limit work per call even if the socket is flooded, so cancellation,
    // retries and the session worker's own timers remain responsive.
    for (int i = 0; i < 128 && failure == Error::None; ++i) {
        Byte frame[Header + Payload + Tag + 1];
        sockaddr_in from{};
#ifdef _WIN32
        int length = sizeof(from);
#else
        socklen_t length = sizeof(from);
#endif
        const int n = recvfrom(fd, reinterpret_cast<char *>(frame), sizeof(frame), 0,
                               reinterpret_cast<sockaddr *>(&from), &length);
        if (n < 0) {
            const int error = lastError();
#ifdef _WIN32
            if (error == WSAEMSGSIZE) continue;
#endif
            if (!blocked(error)) failure = networkError(error);
            break;
        }
        if (n < Header + Tag || n > Header + Payload + Tag) continue;
        const int size = n - Header - Tag;
        const char kind = char(frame[21]);
        const bool endpoint = !peer.sin_port && same(from, hub) && frame[20] == 0 && kind == 'E' && size == 6;
        if (!endpoint && (!peer.sin_port || !same(from, peer) || frame[20] != 1)) continue;
        if (std::memcmp(frame, "SRP1", 4) || std::memcmp(frame + 4, id.data(), id.size())) continue;
        Byte mac[Tag];
        if (!sign(frame, n - Tag, mac) || CRYPTO_memcmp(mac, frame + n - Tag, Tag)) continue;
        Seq seq = 0;
        for (int j = Header - 8; j < Header; ++j) seq = (seq << 8) | frame[j];
        if (endpoint) {
            sockaddr_in candidate{};
            candidate.sin_family = AF_INET;
            std::memcpy(&candidate.sin_addr.s_addr, frame + Header, 4);
            std::memcpy(&candidate.sin_port, frame + Header + 4, 2);
            if (seq || !valid(candidate) || same(candidate, hub)) continue;
            peer = candidate; // Pin once, only from the authenticated rendezvous.
            packet('P');
            packet('B'); // We can receive cumulative ACKs. Old peers ignore this.
            continue;
        }
        if (kind == 'D') {
            if (!size || !seq || seq >= nextRead + Window) continue;
        } else if (size) continue;
        else if (kind == 'A' || kind == 'C') {
            if (!seq) continue;
        } else if (seq) continue;
        else if (kind == 'B') {
            peerCumulative = true;
            continue;
        } else if (kind == 'F') {
            failure = Error::Closed;
            break;
        } else if (kind != 'P' && kind != 'Q') continue;

        const auto now = milliseconds();
        if (lastPeer && now - lastPeer >= 350) recovery.resumed(now);
        lastPeer = now;
        if (kind == 'D') {
            auto &slot = received[seq % Window];
            if (seq >= nextRead && !slot.size) {
                std::memcpy(slot.bytes.data(), frame + Header, size);
                slot.size = size;
                // Receipt and BIO consumption are distinct. Stop at the
                // receive-window edge before the ring wraps into live slots.
                while (cumulative + 1 < nextRead + Window && received[(cumulative + 1) % Window].size)
                    ++cumulative;
            }
            if (peerCumulative && seq <= cumulative) packet('C', cumulative);
            else packet('A', seq); // Also acknowledge duplicates.
        } else if (kind == 'A' || kind == 'C') acknowledge(seq, now, kind == 'C');
        else if (kind == 'P') packet('Q');
        else if (kind == 'Q' && !linked) {
            // The first B may have preceded the peer's endpoint assignment.
            linked = true;
            packet('B');
        }
    }
    tick();
    transmit();
}

void PunchStream::acknowledge(Seq seq, Time now, bool prefix)
{
    if (seq < oldest || seq >= nextSend) return;
    if (!prefix) {
        const auto &acked = sending[seq % Window];
        if (!acked.size) return;
        for (Seq i = oldest; i < seq; ++i) {
            auto &gap = sending[i % Window];
            if (gap.size) recovery.later(gap, acked, now);
        }
    }
    // A prefix can end at a previously selective-ACKed segment. Retire
    // every remaining hole it covers, sampling the newest one only once.
    const Segment *sample = nullptr;
    for (Seq i = prefix ? oldest : seq; i <= seq; ++i) {
        auto &segment = sending[i % Window];
        if (!segment.size) continue;
        segment.size = 0;
        --outstanding;
        sample = &segment;
    }
    if (sample) recovery.ack(*sample, now);
    while (oldest < nextSend && !sending[oldest % Window].size) ++oldest;
}

void PunchStream::transmit()
{
    while (failure == Error::None && count && outstanding < recovery.window() && nextSend - oldest < Window) {
        const int size = std::min(count, Payload);
        auto &segment = sending[nextSend % Window];
        segment.size = Header + size + Tag;
        recovery.sent(segment, milliseconds(), size);
        packet('D', nextSend++, size);
        ++outstanding;
        head += size;
        count -= size;
        if (!count) head = 0;
    }
}

void PunchStream::tick()
{
    const auto now = milliseconds();
    if (now - lastTick < recovery.interval(now) || failure != Error::None) return;
    lastTick = now;
    if (linked && now - lastPeer >= IdleMs) {
        failure = Error::Timeout;
        return;
    }
    if (now >= nextProbe) {
        packet(peer.sin_port ? 'P' : 'R');
        nextProbe = now + (linked ? 1000 : 120);
    }
    // The entire receive batch gets a chance to close gaps before retries.
    int budget = 16;
    for (Seq i = oldest; i < nextSend && budget && failure == Error::None; ++i) {
        auto &segment = sending[i % Window];
        if (!segment.size) continue;
        if (now - segment.first >= IdleMs) {
            failure = Error::Timeout;
            return;
        }
        if (!recovery.retry(segment, now, i == oldest)) continue;
        sendFrame(segment.frame.data(), segment.size, peer);
        --budget;
    }
}

int PunchStream::read(char *out, int n)
{
    // Free occupied ring slots before draining more UDP packets. After a
    // paused BIO read the next datagrams can be a whole window ahead.
    if (!received[nextRead % Window].size) drain();
    int total = 0;
    while (total < n) {
        auto &slot = received[nextRead % Window];
        if (!slot.size) break;
        const int take = std::min(n - total, slot.size - offset);
        std::memcpy(out + total, slot.bytes.data() + offset, take);
        total += take;
        offset += take;
        if (offset == slot.size) {
            slot.size = offset = 0;
            ++nextRead;
        }
    }
    // A final TLS record can contain a denial. Deliver queued bytes before EOF.
    if (total || failure == Error::Closed) return total;
    return failure == Error::None ? -1 : -2;
}

int PunchStream::write(const char *in, int n)
{
    const auto now = milliseconds();
    if (outstanding >= recovery.window() || count || now - lastTick >= recovery.interval(now)) drain();
    if (failure != Error::None) return -2;
    const int take = std::min(n, int(queued.size()) - count);
    if (!take) return -1;
    if (head + count + take > int(queued.size())) {
        std::memmove(queued.data(), queued.data() + head, count);
        head = 0;
    }
    std::memcpy(queued.data() + head + count, in, take);
    count += take;
    transmit();
    return failure == Error::None ? take : -2;
}
}
