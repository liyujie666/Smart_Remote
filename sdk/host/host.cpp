#include <sr/host.h>

namespace sr::host {
using wire::Type;

void Host::begin(std::int64_t now, Options options)
{
    stop();
    m_phase = Phase::Authorizing;
    m_options = options;
    m_since = now;
}

bool Host::grant(std::int64_t now, wire::Grant permissions)
{
    if (m_phase != Phase::Authorizing || now < m_since || tick(now) != Timer::None)
        return false;
    m_phase = Phase::Sharing;
    m_grant = permissions;
    m_lastPeer = now;
    m_lastWarning = now - 5000;
    return true;
}

void Host::stop()
{
    if (m_phase == Phase::Idle) return;
    m_phase = Phase::Idle;
    m_grant = {};
    m_options = {};
    m_stream.reset(m_stream.target(), m_stream.adaptive());
}

Host::Timer Host::tick(std::int64_t now)
{
    Timer result = Timer::None;
    if (m_phase == Phase::Authorizing && now - m_since >= ConsentSeconds * 1000)
        result = Timer::ConsentTimeout;
    else if (m_phase == Phase::Sharing &&
             (now - m_lastPeer > session::LivenessMs || m_stream.stalled(now)))
        result = Timer::Unresponsive;
    if (result != Timer::None) stop();
    return result;
}

bool Host::stopAudio()
{
    if (!audio()) return false;
    m_grant.audio = false;
    return true;
}

bool Host::allowAudio(wire::Bytes packet) const
{
    return audio() && wire::validAudio(packet);
}

bool Host::warnInputBlocked(std::int64_t now)
{
    if (!control() || now - m_lastWarning <= 3000) return false;
    m_lastWarning = now;
    return true;
}

Host::Event Host::receive(wire::Message message, std::int64_t now, Guards guards)
{
    if (m_phase == Phase::Sharing && wire::validSize(message.type, message.payload.size())) {
        const auto event = handle(message, now, guards);
        if (event.action == Action::Input || event.action == Action::Text)
            m_stream.noteInput(now);
        if (event.action != Action::Invalid) return event;
    }
    stop();
    return {Action::Invalid};
}

Host::Event Host::handle(wire::Message message, std::int64_t now, Guards guards)
{
    const auto payload = message.payload;
    switch (message.type) {
    case Type::Ping:
        m_lastPeer = now;
        return {Action::Pong};
    case Type::FrameAck:
        return {m_stream.ack(now) ? Action::FrameAcknowledged : Action::Invalid};
    case Type::VideoFallback:
        // View-only peers must also be able to reject an unusable decoder.
        // In-flight pictures keep their own ordinary, ordered frame ACKs.
        if (!hevcNegotiated()) return {Action::Invalid};
        m_options.hevc = false;
        return {Action::VideoFallback};
    case Type::File:
        // The host chooses each file and destination locally, even in view-only mode.
        return {Action::File};
    case Type::DisplayLimit:
        if (displayNegotiated()) {
            if (const auto size = wire::decodeDisplayLimit(payload))
                return {Action::DisplayLimit, {}, *size};
        }
        return {Action::Invalid};
    default: break;
    }

    if (!control()) return {Action::Invalid};
    switch (message.type) {
    case Type::RequestUpdate:
    case Type::RestartAck:
        return {m_options.peerUpdate ? Action::PeerUpdate : Action::Invalid};
    case Type::DesktopMode:
        // A video size limit alone never authorizes changing the system mode.
        if (canSwitchDisplay()) {
            if (const auto size = wire::decodeDisplayLimit(payload))
                return {Action::DesktopMode, {}, *size};
        }
        return {Action::Invalid};
    case Type::Release:
        return {Action::Release};
    case Type::Text:
        if (!m_options.text || !wire::validText(payload)) return {Action::Invalid};
        if (guards.updateBusy || guards.inputBlocked || guards.pickerOpen)
            return {Action::InputBlocked};
        return {Action::Text};
    case Type::Input: {
        const auto input = wire::decodeInput(payload);
        if (!input) return {Action::Invalid};
        if (guards.updateBusy || guards.pickerOpen) return {Action::Ignore};
        return {guards.inputBlocked ? Action::FilePanelInput : Action::Input, *input};
    }
    default: return {Action::Invalid};
    }
}

bool Host::configure(session::VideoSettings settings, bool adaptive)
{
    if (m_phase != Phase::Idle) return false;
    m_stream.reset(settings, adaptive);
    return true;
}

bool Host::canSendFrame(std::int64_t now, std::int64_t queued, bool audioPending) const
{
    return m_phase == Phase::Sharing && !audioPending && m_stream.ready(now, queued);
}

bool Host::encoded(std::int64_t now, wire::Bytes frame, bool refinement)
{
    if (m_phase != Phase::Sharing) return false;
    const bool jpeg = frame.size() >= 2 && frame[0] == 0xff && frame[1] == 0xd8;
    if (wire::validSize(Type::Frame, frame.size()) &&
        (!wire::isHevcFrame(frame) || (hevcNegotiated() && frame.size() > wire::HevcPrefix.size())) &&
        m_stream.push(now, int(frame.size()), jpeg, refinement))
        return true;
    stop();
    return false;
}

void Host::sample(std::int64_t now, std::int64_t queued, std::int64_t elapsed)
{
    if (m_phase == Phase::Sharing) m_stream.sample(now, queued, elapsed);
}
}
