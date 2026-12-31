#include "lan_stream.h"
#include <sr/wire.h>

#include "punch_stream.h"
#include <openssl/err.h>
#include <openssl/ssl.h>

#include <array>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstring>
#include <string>

namespace sr::lan {
namespace {
using namespace net;
constexpr char Suite[] = "ECDHE-PSK-CHACHA20-POLY1305";
constexpr char Identity[] = "SmartRemote/2";
constexpr std::string_view CursorHevc = "smartremote-text/5", Cursor = "smartremote-text/4",
    Hevc = "smartremote-text/3", Lock = "smartremote-text/2", LegacyText = "smartremote-text/1",
    Display = "smartremote-display/1";

struct Channel {
    Socket fd = Invalid;
    std::unique_ptr<PunchStream> punch;
};

// A non-owning socket BIO keeps WinSock handles pointer-sized and suppresses
// SIGPIPE per send on Linux/Android without changing process signal handlers.
BIO *socketBio(Channel &channel)
{
    using Methods = std::unique_ptr<BIO_METHOD, decltype(&BIO_meth_free)>;
    static const Methods methods = [] {
        Methods m(BIO_meth_new(BIO_TYPE_SOURCE_SINK | BIO_get_new_index(), "LAN"), BIO_meth_free);
        if (!m) return m;
        auto read = [](BIO *bio, char *out, int n) -> int {
            BIO_clear_retry_flags(bio);
            auto &io = *static_cast<Channel *>(BIO_get_data(bio));
            const int count = io.punch ? io.punch->read(out, n) : int(recv(io.fd, out, n, 0));
            if (count == -1 && (io.punch || blocked(lastError()))) BIO_set_retry_read(bio);
            return count;
        };
        auto write = [](BIO *bio, const char *data, int n) -> int {
            BIO_clear_retry_flags(bio);
            auto &io = *static_cast<Channel *>(BIO_get_data(bio));
            const int count = io.punch ? io.punch->write(data, n) : int(send(io.fd, data, n, SendFlags));
            if (count == -1 && (io.punch || blocked(lastError()))) BIO_set_retry_write(bio);
            return count;
        };
        auto ctrl = [](BIO *, int cmd, long, void *) -> long { return cmd == BIO_CTRL_FLUSH; };
        if (!BIO_meth_set_read(m.get(), read) || !BIO_meth_set_write(m.get(), write)
            || !BIO_meth_set_ctrl(m.get(), ctrl)) m.reset();
        return m;
    }();
    BIO *bio = methods ? BIO_new(methods.get()) : nullptr;
    if (bio) {
        BIO_set_data(bio, &channel);
        BIO_set_init(bio, 1);
    }
    return bio;
}

std::string_view trim(std::string_view text)
{
    constexpr std::string_view spaces = " \t\n\r\f\v";
    const auto first = text.find_first_not_of(spaces);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

bool endpoint(std::string_view ip, sockaddr_in &out, bool relay = false)
{
    ip = trim(ip);
    out.sin_family = AF_INET;
    out.sin_port = htons(wire::Port);
#ifdef SR_LAN_LOOPBACK_TEST
    if (ip.starts_with("127.0.0.1:")) {
        ip.remove_prefix(10);
        std::uint16_t port = 0;
        const auto end = ip.data() + ip.size();
        auto result = std::from_chars(ip.data(), end, port);
        if (result.ec != std::errc{} || result.ptr != end || !port) return false;
        out.sin_port = htons(port);
        ip = "127.0.0.1";
    }
    if (ip == "127.0.0.1") {
        out.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return true;
    }
#endif
    char address[INET_ADDRSTRLEN]{};
    if (ip.empty() || ip.size() >= sizeof(address) || ip.find('\0') != ip.npos) return false;
    std::memcpy(address, ip.data(), ip.size());
    if (inet_pton(AF_INET, address, &out.sin_addr) != 1) return false;
    const auto v = ntohl(out.sin_addr.s_addr);
    if (relay) return (v >> 24) > 0 && (v >> 24) != 127 && (v >> 24) < 224;
    return (v >> 24) == 10 || (v >> 20) == 0xac1 || (v >> 16) == 0xc0a8 || (v >> 16) == 0xa9fe;
}

struct Key {
    std::array<unsigned char, 32> bytes{};
    unsigned int length = 0;
    ~Key() { OPENSSL_cleanse(bytes.data(), bytes.size()); }

    bool parse(std::string_view code)
    {
        if (code.size() > 64) return false;
        constexpr std::string_view alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        constexpr unsigned int codeSize = 24;
        for (char ch : trim(code)) {
            if (ch == '-' || ch == ' ') continue;
            if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
            if (length == codeSize || alphabet.find(ch) == alphabet.npos) return false;
            bytes[length++] = ch;
        }
        return length == codeSize;
    }
};

unsigned int psk(SSL *ssl, const char *hint, char *identity, unsigned int identitySize,
                 unsigned char *secret, unsigned int secretSize)
{
    const auto *key = static_cast<Key *>(SSL_get_app_data(ssl));
    if (!key || !hint || std::strcmp(hint, Identity) || identitySize < sizeof(Identity)
        || secretSize < key->length) return 0;
    std::memcpy(identity, Identity, sizeof(Identity));
    std::memcpy(secret, key->bytes.data(), key->length);
    return key->length;
}

// The viewer never registers a room or sends its TLS secret to the relay.
// Complete this short, fixed-length preface before starting desktop TLS.
Error joinRelay(Socket fd, std::span<const std::uint8_t> room, const Deadline &deadline)
{
    auto transfer = [&](char *p, int remaining, bool writing) {
        while (remaining) {
            if (auto error = deadline.check(); error != Error::None) return error;
            const int n = writing ? send(fd, p, remaining, SendFlags) : recv(fd, p, remaining, 0);
            if (!n) return Error::Closed;
            if (n < 0) {
                const int e = lastError();
                if (!blocked(e)) return networkError(e);
                if (ready(fd, 20, writing) < 0 && !blocked(lastError())) return networkError(lastError());
                continue;
            }
            p += n;
            remaining -= n;
        }
        return Error::None;
    };
    char nonce[32];
    if (auto e = transfer(nonce, sizeof(nonce), false); e != Error::None) return e;
    char request[5 + 32 + 32] = "SR2/V";
    std::memcpy(request + 5, room.data(), room.size());
    const auto response = transfer(request, sizeof(request), true);
    OPENSSL_cleanse(request, sizeof(request));
    if (response != Error::None) return response;
    char status = 0;
    if (auto e = transfer(&status, 1, false); e != Error::None) return e;
    return status == 'S' ? Error::None : Error::Network;
}
}

struct Stream::Connection : Channel {
    Connection(bool codec, bool shape) : offerHevc(codec), offerCursor(shape) {}
    const bool offerHevc, offerCursor;
    bool hevc = false, cursorShape = false;
#ifdef _WIN32
    WSADATA data{};
    bool started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
#endif
    SSL *ssl = nullptr;
    bool display = false, text = false, lockState = false, canShutdown = false;
    int pending = SSL_ERROR_NONE;

    ~Connection()
    {
        if (ssl) {
            if (canShutdown) SSL_shutdown(ssl); // Single nonblocking close_notify attempt.
            SSL_free(ssl);
        }
        punch.reset();
        if (fd != Invalid) release(fd);
#ifdef _WIN32
        if (started) WSACleanup();
#endif
    }

    Error open(const sockaddr_in &peer, Key &key, std::span<const std::uint8_t> room,
               const Deadline &deadline)
    {
#ifdef _WIN32
        fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd == Invalid) return networkError(lastError());
        u_long nonblocking = 1;
        if (ioctlsocket(fd, FIONBIO, &nonblocking)) return networkError(lastError());
#else
        fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
        if (fd == Invalid) return networkError(lastError());
#endif
        const int on = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&on), sizeof(on));
        if (::connect(fd, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer))) {
            const int e = lastError();
            if (!blocked(e)) return networkError(e);
            for (;;) {
                if (auto error = deadline.check(); error != Error::None) return error;
                const int rc = ready(fd, 20, true);
                if (rc > 0) break;
                if (rc < 0 && !blocked(lastError())) return networkError(lastError());
            }
            int status = 0;
#ifdef _WIN32
            int n = sizeof(status);
#else
            socklen_t n = sizeof(status);
#endif
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&status), &n))
                return networkError(lastError());
            if (status) return networkError(status);
        }
        if (!room.empty()) {
            if (auto e = joinRelay(fd, room, deadline); e != Error::None) return e;
        }
        return handshake(key, deadline);
    }

    Error handshake(Key &key, const Deadline &deadline)
    {
        std::string offers;
        const auto offer = [&](std::string_view name) {
            offers.push_back(char(name.size()));
            offers.append(name);
        };
        if (offerCursor && offerHevc) offer(CursorHevc);
        if (offerCursor) offer(Cursor);
        if (offerHevc) offer(Hevc);
        offer(Lock);
        offer(LegacyText);
        offer(Display);
        std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
        if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION)
            || !SSL_CTX_set_max_proto_version(ctx.get(), TLS1_2_VERSION)
            || !SSL_CTX_set_cipher_list(ctx.get(), Suite)
            || SSL_CTX_set_alpn_protos(ctx.get(), reinterpret_cast<const unsigned char *>(offers.data()),
                                       static_cast<unsigned>(offers.size()))) return Error::Tls;
        SSL_CTX_set_options(ctx.get(), SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_TICKET | SSL_OP_NO_COMPRESSION);
        SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
        SSL_CTX_set_psk_client_callback(ctx.get(), psk);
        ssl = SSL_new(ctx.get());
        if (!ssl || !SSL_set_app_data(ssl, &key)) return Error::Tls;
        auto bio = socketBio(*this);
        if (!bio) return Error::Tls;
        SSL_set_bio(ssl, bio, bio);
        SSL_set_mode(ssl, SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_ENABLE_PARTIAL_WRITE);
        for (;;) {
            if (auto error = deadline.check(); error != Error::None) return error;
            ERR_clear_error();
            const int rc = SSL_connect(ssl);
            if (rc == 1) break;
            const int reason = SSL_get_error(ssl, rc);
            if (reason != SSL_ERROR_WANT_READ && reason != SSL_ERROR_WANT_WRITE) return Error::Tls;
            if (punch) punch->wait(20);
            else if (ready(fd, 20, reason == SSL_ERROR_WANT_WRITE) < 0 && !blocked(lastError()))
                return networkError(lastError());
        }
        if (!SSL_set_app_data(ssl, nullptr) || SSL_version(ssl) != TLS1_2_VERSION
            || std::strcmp(SSL_get_cipher_name(ssl), Suite) || SSL_session_reused(ssl)) return Error::Tls;
        const unsigned char *proto = nullptr;
        unsigned int n = 0;
        SSL_get0_alpn_selected(ssl, &proto, &n);
        const auto selected = n ? std::string_view(reinterpret_cast<const char *>(proto), n) : std::string_view{};
        cursorShape = offerCursor && (selected == Cursor || (offerHevc && selected == CursorHevc));
        hevc = offerHevc && (selected == Hevc || (cursorShape && selected == CursorHevc));
        lockState = cursorShape || hevc || selected == Lock;
        text = lockState || selected == LegacyText;
        if (n && !text && selected != Display) return Error::Tls;
        display = n != 0;
        canShutdown = true;
        return deadline.check();
    }

    int result(int rc, bool writing)
    {
        if (rc > 0) {
            pending = SSL_ERROR_NONE;
            canShutdown = true;
            return rc;
        }
        pending = SSL_get_error(ssl, rc);
        canShutdown = !writing && pending == SSL_ERROR_WANT_READ;
        return pending == SSL_ERROR_WANT_READ || pending == SSL_ERROR_WANT_WRITE ? 0 : -1;
    }
};

Stream::Stream() = default;
Stream::~Stream() = default;

Error Stream::connect(std::string_view ip, std::string_view code, const std::atomic_bool &cancelled)
{
    close();
    if (cancelled.load()) return Error::Cancelled;
    auto pending = std::make_unique<Connection>(m_offerHevc, m_offerCursorShape);
#ifdef _WIN32
    if (!pending->started) return Error::Network;
#endif
    sockaddr_in peer{};
    Key key;
    if (!endpoint(ip, peer) || !key.parse(code)) return Error::Invalid;
    const auto error = pending->open(peer, key, {}, {Clock::now() + std::chrono::seconds(8), cancelled});
    if (error == Error::None) connection = std::move(pending);
    return error;
}

Error Stream::connectRoute(std::string_view ip, std::uint16_t port,
                           std::span<const std::uint8_t> secret, std::span<const std::uint8_t> room,
                           const std::atomic_bool &cancelled)
{
    close();
    if (cancelled.load()) return Error::Cancelled;
    if (!port || ip.find(':') != ip.npos || secret.size() != 32 ||
        (!room.empty() && room.size() != 32)) return Error::Invalid;
    auto pending = std::make_unique<Connection>(m_offerHevc, m_offerCursorShape);
#ifdef _WIN32
    if (!pending->started) return Error::Network;
#endif
    sockaddr_in peer{};
    if (!endpoint(ip, peer, !room.empty())) return Error::Invalid;
    peer.sin_port = htons(port);
    Key key;
    key.length = secret.size();
    std::memcpy(key.bytes.data(), secret.data(), key.length);
    const auto timeout = std::chrono::milliseconds(room.empty() ? 1500 : 12000);
    const auto error = pending->open(peer, key, room, {Clock::now() + timeout, cancelled});
    if (error == Error::None) connection = std::move(pending);
    return error;
}

Error Stream::connectPunch(std::string_view ip, std::uint16_t port,
                           std::span<const std::uint8_t> secret, std::span<const std::uint8_t> punchKey,
                           const std::atomic_bool &cancelled)
{
    close();
    if (cancelled.load()) return Error::Cancelled;
    if (!port || ip.find(':') != ip.npos || secret.size() != 32 || punchKey.size() != 32)
        return Error::Invalid;
    auto pending = std::make_unique<Connection>(m_offerHevc, m_offerCursorShape);
#ifdef _WIN32
    if (!pending->started) return Error::Network;
#endif
    sockaddr_in hub{};
    if (!endpoint(ip, hub, true)) return Error::Invalid;
    hub.sin_port = htons(port);
    const auto start = Clock::now();
    pending->punch = std::make_unique<PunchStream>();
    const auto result = pending->punch->discover(hub, punchKey, {start + std::chrono::seconds(4), cancelled});
    if (result != Error::None) return result;
    Key key;
    key.length = secret.size();
    std::memcpy(key.bytes.data(), secret.data(), key.length);
    const auto error = pending->handshake(key, {start + std::chrono::milliseconds(5700), cancelled});
    if (error == Error::None) connection = std::move(pending);
    return error;
}

bool Stream::displayLimit() const { return connection && connection->display; }
bool Stream::textInput() const { return connection && connection->text; }
bool Stream::desktopLock() const { return connection && connection->lockState; }
bool Stream::hevc() const { return connection && connection->hevc; }
bool Stream::cursorShape() const { return connection && connection->cursorShape; }
bool Stream::punchLost() const
{
    return connection && connection->punch && connection->punch->lost()
        && !(SSL_get_shutdown(connection->ssl) & SSL_RECEIVED_SHUTDOWN);
}
void Stream::close() { connection.reset(); }

int Stream::read(std::span<std::uint8_t> buffer)
{
    if (!connection || buffer.empty() || buffer.size() > INT_MAX) return -1;
    ERR_clear_error();
    return connection->result(SSL_read(connection->ssl, buffer.data(), static_cast<int>(buffer.size())), false);
}

int Stream::write(std::span<const std::uint8_t> bytes)
{
    if (!connection || bytes.empty() || bytes.size() > INT_MAX) return -1;
    ERR_clear_error();
    return connection->result(SSL_write(connection->ssl, bytes.data(), static_cast<int>(bytes.size())), true);
}

void Stream::wait(int milliseconds, bool writing)
{
    if (!connection || milliseconds <= 0) return;
    if (connection->pending == SSL_ERROR_WANT_READ) writing = false;
    if (connection->pending == SSL_ERROR_WANT_WRITE) writing = true;
    if (!writing && SSL_pending(connection->ssl)) return;
    if (connection->punch) connection->punch->wait(milliseconds);
    else ready(connection->fd, milliseconds, writing);
}
}
