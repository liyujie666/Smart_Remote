#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace sr::lan {
enum class Error { None, Invalid, Permission, Network, Tls, Timeout, Cancelled, Closed };

// Confined to the session worker. Only the cancellation flag is shared.
class Stream {
public:
    Stream();
    ~Stream();
    Stream(const Stream &) = delete;
    Stream &operator=(const Stream &) = delete;

    // Only offer the extension if this viewer has a HEVC output path.
    void offerHevc(bool enable) { m_offerHevc = enable; }
    bool hevc() const;
    void offerCursorShape(bool enable) { m_offerCursorShape = enable; }
    bool cursorShape() const;
    // A single deadline covers TCP and TLS. Numeric IPv4 only, no DNS or proxy.
    Error connect(std::string_view ip, std::string_view code, const std::atomic_bool &cancelled);
    // A nonempty room selects the Hub's relay endpoint. Route secrets are
    // binary session keys, never manual connection codes.
    Error connectRoute(std::string_view ip, std::uint16_t port,
                       std::span<const std::uint8_t> secret, std::span<const std::uint8_t> room,
                       const std::atomic_bool &cancelled);
    // Use the authenticated Hub's signalling address and port for UDP
    // rendezvous. punchKey authenticates SRP1 only. TLS still uses secret.
    Error connectPunch(std::string_view ip, std::uint16_t port,
                       std::span<const std::uint8_t> secret, std::span<const std::uint8_t> punchKey,
                       const std::atomic_bool &cancelled);
    bool displayLimit() const;
    bool textInput() const;
    bool desktopLock() const;
    // True only for an ungraceful UDP outage, never an authenticated Close.
    bool punchLost() const;

    // Return byte count, 0 if blocked, -1 on error or EOF. After a blocked
    // write retry the same bytes and length before starting any other I/O.
    int read(std::span<std::uint8_t> buffer);
    int write(std::span<const std::uint8_t> bytes);
    void wait(int milliseconds, bool writing);
    void close();

private:
    bool m_offerHevc = false;
    bool m_offerCursorShape = false;
    struct Connection;
    std::unique_ptr<Connection> connection;
};
}
