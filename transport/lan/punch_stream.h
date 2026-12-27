#pragma once
#include "socket_ops.h"
#include <array>

namespace sr::lan::net {
// The viewer side of the SRP1 byte stream (src/punch.cpp). All traffic,
// including the first and last TLS records, passes through the same socket.
// The session worker drives the timers while servicing its nonblocking BIO.
class PunchStream final {
public:
    PunchStream() = default;
    ~PunchStream();
    PunchStream(const PunchStream &) = delete;
    PunchStream &operator=(const PunchStream &) = delete;

    Error discover(const sockaddr_in &server, std::span<const std::uint8_t> key,
                   const Deadline &deadline);
    // BIO convention here: 0 means EOF, -1 means retry, -2 is a fatal error.
    int read(char *out, int n);
    int write(const char *in, int n);
    void wait(int milliseconds);
    bool lost() const { return failure == Error::Network || failure == Error::Timeout; }

private:
    using Byte = std::uint8_t;
    using Seq = std::uint64_t;
    using Time = std::int64_t;
    static constexpr int Header = 30, Tag = 16, Payload = 1152, Window = 192;
    using Frame = std::array<Byte, Header + Payload + Tag>;
    struct Segment {
        Frame frame;
        int size = 0, timeouts = 0, laterAcks = 0;
        Time first = 0, last = 0;
        bool fastRetry = false;
        bool retried() const { return fastRetry || timeouts; }
    };
    struct Chunk {
        std::array<Byte, Payload> bytes;
        int size = 0;
    };

    Socket fd = Invalid;
    sockaddr_in hub{}, peer{};
    std::array<Byte, 32> key{};
    std::array<Byte, Tag> id{};
    bool linked = false;
    Error failure = Error::None;

    // Sequence numbers never span more than Window slots. Acknowledging
    // out-of-order traffic may not advance the left edge past a gap.
    std::array<Segment, Window> sending;
    std::array<Chunk, Window> received;
    Seq oldest = 1, nextSend = 1, nextRead = 1;
    int offset = 0, outstanding = 0;
    std::array<Byte, 128 * 1024> queued;
    int head = 0, count = 0;
    int limit = 12, threshold = Window, credits = 0, rtt = 80;
    Time lastPeer = 0, nextProbe = 0, nextTick = 0, lastCut = -1000;

    bool sign(const Byte *bytes, int n, Byte *tag);
    void sendFrame(const Byte *bytes, int n, const sockaddr_in &to);
    void packet(char kind, Seq seq = 0, int size = 0);
    void drain();
    void acknowledge(Seq seq, Time now);
    void transmit();
    void tick();
};
}
