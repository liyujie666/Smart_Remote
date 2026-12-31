#include <sr/viewer_role.h>

namespace sr::viewer {
using wire::Type;

void Viewer::begin(std::int64_t now, bool routed)
{
    stop();
    Base::begin(now, routed);
}

bool Viewer::connected(std::int64_t now, Options options)
{
    // A peer that only supports a stream size hint cannot change the desktop.
    options.desktopMode = options.displayLimit && options.desktopMode;
    if (!Base::connected(now, {options.desktopMode, options.peerUpdate, options.requireControl,
                               options.desktopLock, options.cursorShape}))
        return false;
    m_options = options;
    return true;
}

void Viewer::stop()
{
    Base::stop();
    m_options = {};
    m_limit = {};
    m_requested = {};
}

Viewer::Timer Viewer::tick(std::int64_t now)
{
    const auto result = Base::tick(now);
    if (result != Timer::None && result != Timer::Ping) stop();
    return result;
}

Viewer::Event Viewer::receive(wire::Message message, std::int64_t now)
{
    if (!Base::receive(message, now)) {
        stop();
        return {};
    }
    switch (message.type) {
    case Type::Deny:
        stop();
        return {Action::Deny};
    case Type::Grant: return {Action::Grant};
    case Type::Frame:
        if (!wire::isHevcFrame(message.payload)) return {Action::Frame};
        if (!m_options.hevc || message.payload.size() == wire::HevcPrefix.size()) break;
        return {.action = Action::Frame, .hevc = true};
    case Type::Pong: return {Action::Pong};
    case Type::InputBlocked: return {Action::InputBlocked};
    case Type::CursorShape: return {Action::CursorShape};
    case Type::DesktopLock:
        // The host restores its physical mode on lock. A fresh request for
        // the same size must still be possible once the desktop returns.
        if (desktopLocked()) m_requested = {};
        return {Action::DesktopLock};
    case Type::Audio: return {Action::Audio};
    case Type::AudioStopped: return {Action::AudioStopped};
    case Type::File: return {Action::File};
    case Type::HostVersion:
    case Type::UpdateStatus:
    case Type::Restart: return {Action::PeerUpdate};
    case Type::DesktopResult: {
        // The session already checked the nine-byte envelope and capabilities.
        const auto bytes = message.payload;
        const auto requested = wire::decodeDisplayLimit(bytes.first(4));
        const auto actual = wire::decodeDisplayLimit(bytes.subspan(4, 4));
        if (!requested || !actual || bytes[8] > 1) break;
        const bool current = *requested == m_requested;
        const bool success = bytes[8] && (!requested->width || *actual == *requested);
        // A late result still reports physical pixels, but it may not cancel
        // a more recent request. Permit a failed current mode to be retried.
        if (current && !success) m_requested = {};
        return {Action::DesktopResult, *requested, *actual, current, success};
    }
    default: break;
    }
    stop();
    return {};
}

std::optional<std::array<std::uint8_t, 8>> Viewer::input(wire::Input event, bool paused) const
{
    if (!canSendInput(paused)) return std::nullopt;
    const auto bytes = wire::encodeInput(event);
    if (!wire::decodeInput(bytes)) return std::nullopt;
    return bytes;
}

bool Viewer::canSendText(wire::Bytes text, bool paused) const
{
    return m_options.text && canSendInput(paused) && wire::validText(text);
}

std::optional<Viewer::Dimensions> Viewer::requestDisplay(wire::DisplaySize limit)
{
    if (!displayNegotiated() || m_limit == limit) return std::nullopt;
    const auto encoded = wire::encodeDisplayLimit(limit);
    if (encoded) m_limit = limit;
    return encoded;
}

std::optional<Viewer::Dimensions> Viewer::requestDesktopMode(wire::DisplaySize pixels)
{
    if (!canSwitchDisplay() || m_requested == pixels) return std::nullopt;
    const auto encoded = wire::encodeDisplayLimit(pixels);
    if (encoded) m_requested = pixels;
    return encoded;
}
}
