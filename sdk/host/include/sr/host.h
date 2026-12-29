#pragma once

#include <sr/stream_control.h>
#include <sr/wire.h>

namespace sr::host {
// One instance per serial session adapter. All timestamps are monotonic ms.
// A host begins only after TLS verification and, for account calls, route commit.
class Host {
public:
    enum class Phase { Idle, Authorizing, Sharing };
    enum class Timer { None, ConsentTimeout, Unresponsive };
    static constexpr int ConsentSeconds = sr::session::ConsentSeconds;
    struct Options {
        bool displayLimit = false;
        bool desktopMode = false;
        bool peerUpdate = false;
        bool text = false;
        bool hevc = false;
    };
    struct Guards {
        bool updateBusy = false;
        bool inputBlocked = false;
        bool pickerOpen = false;
    };
    enum class Action {
        Invalid, Ignore, Pong, FrameAcknowledged, DisplayLimit, DesktopMode,
        Release, Text, InputBlocked, Input, FilePanelInput, File, PeerUpdate, VideoFallback
    };
    struct Event {
        Action action;
        wire::Input input{};
        wire::DisplaySize size{};
    };

    void begin(std::int64_t now, Options options);
    // Explicit local approval or an already-verified trust/restore decision.
    // A transport send failure after grant must call stop().
    bool grant(std::int64_t now, wire::Grant permissions);
    void stop();
    Timer tick(std::int64_t now);
    Phase phase() const { return m_phase; }
    bool control() const { return m_grant.control; }
    bool audio() const { return m_grant.audio; }
    bool displayNegotiated() const { return m_phase == Phase::Sharing && m_options.displayLimit; }
    bool hevcNegotiated() const { return m_phase == Phase::Sharing && m_options.hevc; }
    bool canSwitchDisplay() const { return displayNegotiated() && control() && m_options.desktopMode; }
    bool stopAudio();
    bool allowAudio(wire::Bytes packet) const;
    bool warnInputBlocked(std::int64_t now);

    // Invalid is terminal. File and PeerUpdate must also pass their respective
    // transaction handlers. Text is validated UTF-16BE in the original message.
    Event receive(wire::Message message, std::int64_t now, Guards guards);

    const session::StreamControl &stream() const { return m_stream; }
    bool configure(session::VideoSettings settings, bool adaptive);
    bool canSendFrame(std::int64_t now, std::int64_t queued, bool audioPending) const;
    // After admission a reference frame must be sent or the session ended.
    // Refinement is local accounting metadata. The wire ACK stays unchanged.
    bool encoded(std::int64_t now, wire::Bytes frame, bool refinement = false);
    void sample(std::int64_t now, std::int64_t queued, std::int64_t elapsed);

private:
    Event handle(wire::Message message, std::int64_t now, Guards guards);
    Phase m_phase = Phase::Idle;
    Options m_options;
    wire::Grant m_grant;
    std::int64_t m_since = 0, m_lastPeer = 0, m_lastWarning = 0;
    session::StreamControl m_stream;
};
}
