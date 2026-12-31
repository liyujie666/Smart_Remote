#pragma once

#include <sr/viewer.h>

namespace sr::viewer {
// The network adapter owns the socket and serializes all calls to this role.
// Payloads stay with the caller. Events carry the parsed data needed by the UI.
class Viewer : private session::Viewer {
    using Base = session::Viewer;
public:
    using Base::Phase;
    using Base::Timer;
    using Base::FrameId;
    using Base::HandshakeMs;
    using Base::RouteMs;
    using Base::ConsentSeconds;
    using Base::PingMs;
    using Base::phase;
    using Base::control;
    using Base::desktopLocked;
    using Base::audio;
    using Base::latency;
    using Base::canSendInput;
    using Base::latestFrame;
    using Base::oldestFrame;
    using Base::decoded;

    struct Options {
        bool displayLimit = false;
        bool desktopMode = false;
        bool peerUpdate = false;
        bool requireControl = false;
        bool text = false;
        bool desktopLock = false;
        bool hevc = false;
        bool cursorShape = false;
    };
    enum class Action {
        Invalid, Deny, Grant, Frame, Pong, InputBlocked, Audio, AudioStopped,
        DesktopResult, File, PeerUpdate, DesktopLock, CursorShape
    };
    struct Event {
        Action action = Action::Invalid;
        wire::DisplaySize requested{}, actual{};
        bool current = false; // matches the latest request
        bool success = false; // successful restore or exact mode match
        bool hevc = false; // Frame payload begins with wire::HevcPrefix
    };

    void begin(std::int64_t now, bool routed);
    bool connected(std::int64_t now, Options options);
    void stop();
    Timer tick(std::int64_t now);
    Event receive(wire::Message message, std::int64_t now);

    bool displayNegotiated() const { return phase() == Phase::Viewing && m_options.displayLimit; }
    bool canSwitchDisplay() const { return canSendInput(false) && m_options.desktopMode; }
    bool textNegotiated() const { return control() && m_options.text; }
    bool canRelease() const { return control(); }
    bool canSendText(wire::Bytes text, bool paused) const;
    std::optional<std::array<std::uint8_t, 8>> input(wire::Input event, bool paused) const;

    // Transmit returned bytes immediately. A failed write ends this session.
    using Dimensions = std::array<std::uint8_t, 4>;
    std::optional<Dimensions> requestDisplay(wire::DisplaySize limit);
    std::optional<Dimensions> requestDesktopMode(wire::DisplaySize pixels);
private:
    Options m_options{};
    wire::DisplaySize m_limit{}, m_requested{};
};
}
