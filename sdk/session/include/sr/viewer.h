#pragma once

#include <sr/stream_control.h>
#include <sr/wire.h>

namespace sr::session {
// Called serially by the transport adapter. All timestamps use a monotonic
// millisecond clock. A terminal result clears grants before returning.
class Viewer {
public:
    enum class Phase { Idle, Connecting, Waiting, Viewing };
    enum class Timer { None, Ping, ConnectTimeout, WaitTimeout, Unresponsive };
    struct Options {
        bool desktopMode;
        bool peerUpdate;
        bool requireControl; // reconnect after a host update
        bool desktopLock = false;
        bool cursorShape = false;
    };

    static constexpr int HandshakeMs = 8000;
    static constexpr int RouteMs = 35000;
    static constexpr int ConsentSeconds = sr::session::ConsentSeconds;
    static constexpr int PingMs = 2000;

    void begin(std::int64_t now, bool routed);
    bool connected(std::int64_t now, Options options);
    void stop();
    Timer tick(std::int64_t now);
    // Call only after validating the transport and framing. Invalid messages
    // terminate the session. Extension payloads still belong to their handlers.
    bool receive(wire::Message message, std::int64_t now);
    Phase phase() const { return m_phase; }
    bool control() const { return m_grant.control; }
    bool audio() const { return m_grant.audio; }
    bool desktopLocked() const { return m_desktopLocked; }
    bool canSendInput(bool paused) const { return control() && !paused && !desktopLocked(); }
    int latency() const { return m_latency; }

    // Frame tickets are local, monotonic across reconnects, never on the wire.
    using FrameId = std::uint64_t;
    FrameId latestFrame() const { return m_latest; }
    FrameId oldestFrame() const;
    bool decoded(FrameId frame, std::int64_t now);

private:
    bool handle(wire::Message message, std::int64_t now);

    Phase m_phase = Phase::Idle;
    Options m_options{};
    wire::Grant m_grant;
    std::int64_t m_deadline = 0, m_lastPeer = 0, m_pingAt = 0;
    bool m_desktopLocked = false;
    bool m_pingPending = false;
    int m_latency = -1;
    StreamControl m_frames;
    FrameId m_latest = 0;
};
}
