#include <sr/viewer.h>

namespace sr::session {
using wire::Type;

void Viewer::stop()
{
    if (m_phase == Phase::Idle) return;
    m_phase = Phase::Idle;
    m_options = {};
    m_grant = {};
    m_desktopLocked = false;
    m_pingPending = false;
    m_latency = -1;
    if (m_frames.pendingCount()) m_frames.reset({}, false);
}

void Viewer::begin(std::int64_t now, bool routed)
{
    stop();
    m_phase = Phase::Connecting;
    // Match the existing >= 35 s route timeout and > 8 s TLS timeout.
    m_deadline = now + (routed ? RouteMs : HandshakeMs + 1);
}

bool Viewer::connected(std::int64_t now, Options options)
{
    if (m_phase != Phase::Connecting) return false;
    m_phase = Phase::Waiting;
    m_options = options;
    // A viewer only tracks outstanding decodes. It never samples encoder load.
    m_frames.reset({}, false);
    // The desktop tests whole elapsed seconds > ConsentSeconds + 5.
    m_deadline = now + (ConsentSeconds + 6) * 1000;
    return true;
}

Viewer::Timer Viewer::tick(std::int64_t now)
{
    Timer result = Timer::None;
    switch (m_phase) {
    case Phase::Idle: break;
    case Phase::Connecting:
        if (now >= m_deadline) result = Timer::ConnectTimeout;
        break;
    case Phase::Waiting:
        if (now >= m_deadline) result = Timer::WaitTimeout;
        break;
    case Phase::Viewing:
        if (now - m_lastPeer > LivenessMs || m_frames.stalled(now)) {
            result = Timer::Unresponsive;
        } else if (!m_pingPending && now - m_pingAt >= PingMs) {
            m_pingAt = now;
            m_pingPending = true;
            return Timer::Ping;
        }
        break;
    }
    if (result != Timer::None) stop();
    return result;
}

bool Viewer::receive(wire::Message message, std::int64_t now)
{
    if (wire::validSize(message.type, message.payload.size()) && handle(message, now)) return true;
    stop();
    return false;
}

bool Viewer::handle(wire::Message message, std::int64_t now)
{
    const auto payload = message.payload;
    if (m_phase == Phase::Waiting) {
        if (message.type == Type::Deny) {
            stop();
            return true;
        }
        if (message.type != Type::Grant) return false;
        const auto grant = wire::decodeGrant(payload);
        if (!grant || (m_options.requireControl && !grant->control)) return false;
        m_grant = *grant;
        m_phase = Phase::Viewing;
        m_lastPeer = now;
        m_pingAt = now - PingMs;
        return true;
    }
    if (m_phase != Phase::Viewing) return false;
    switch (message.type) {
    case Type::Pong:
        if (!m_pingPending) return false;
        m_lastPeer = now;
        m_latency = int(now - m_pingAt);
        m_pingPending = false;
        return true;
    case Type::Frame:
        if (!m_frames.push(now, int(payload.size()), false)) return false;
        ++m_latest;
        return true;
    case Type::Audio: return audio() && wire::validAudio(payload);
    case Type::AudioStopped:
        if (!audio()) return false;
        m_grant.audio = false;
        return true;
    case Type::DesktopLock:
        if (!m_options.desktopLock || payload[0] > 1) return false;
        // This notification suspends input, never authorizes it or refreshes liveness.
        m_desktopLocked = payload[0] == 1;
        return true;
    case Type::InputBlocked: return control();
    case Type::CursorShape:
        return m_options.cursorShape && canSendInput(false)
            && payload[0] <= std::uint8_t(wire::Cursor::Wait);
    case Type::DesktopResult: return control() && m_options.desktopMode;
    case Type::HostVersion:
    case Type::UpdateStatus:
    case Type::Restart: return control() && m_options.peerUpdate;
    case Type::File: return true;
    default: return false;
    }
}

Viewer::FrameId Viewer::oldestFrame() const
{
    const auto count = m_frames.pendingCount();
    return count ? m_latest - count + 1 : 0;
}

bool Viewer::decoded(FrameId frame, std::int64_t now)
{
    return m_phase == Phase::Viewing && frame && frame == oldestFrame() && m_frames.ack(now);
}
}
