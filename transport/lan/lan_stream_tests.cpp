#include "lan_stream.h"
#include <sr/lan_viewer.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
using Length = int;
constexpr Socket BadSocket = INVALID_SOCKET;
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
using Length = socklen_t;
constexpr Socket BadSocket = -1;
void closesocket(Socket s) { ::close(s); }
#endif
#include <openssl/ssl.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {
using namespace std::chrono_literals;
using sr::lan::Error;
using sr::lan::Stream;

void check(bool ok, int line)
{
    if (!ok) {
        std::fprintf(stderr, "LAN test failed on line %d\n", line);
        std::abort();
    }
}
#define CHECK(x) check((x), __LINE__)

constexpr char Code[] = "abcd-efgh jklm-npqr-stuv-wxyz";
constexpr char Key[] = "ABCDEFGHJKLMNPQRSTUVWXYZ";
constexpr char Identity[] = "SmartRemote/2";
constexpr char Suite[] = "ECDHE-PSK-CHACHA20-POLY1305";

struct Listener {
    Socket fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    std::string address;
    std::uint16_t port = 0;
    Listener()
    {
        CHECK(fd != BadSocket);
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(::bind(fd, reinterpret_cast<sockaddr *>(&local), sizeof(local)) == 0);
        CHECK(listen(fd, 1) == 0);
        Length n = sizeof(local);
        CHECK(getsockname(fd, reinterpret_cast<sockaddr *>(&local), &n) == 0);
        port = ntohs(local.sin_port);
        address = "127.0.0.1:" + std::to_string(port);
    }
    ~Listener() { closesocket(fd); }
};

unsigned int serverKey(SSL *, const char *identity, unsigned char *data, unsigned int size)
{
    if (!identity || std::strcmp(identity, Identity) || size < sizeof(Key) - 1) return 0;
    std::memcpy(data, Key, sizeof(Key) - 1);
    return sizeof(Key) - 1;
}

enum class Offer { CursorHevc, Cursor, LegacyHevc, Hevc, Lock, Text, Display, OldHost };

int negotiate(SSL *, const unsigned char **selected, unsigned char *length,
              const unsigned char *offers, unsigned int n, void *option)
{
    const auto choice = *static_cast<const Offer *>(option);
    const auto cursor = choice == Offer::CursorHevc || choice == Offer::Cursor;
    if (cursor || choice == Offer::LegacyHevc) {
        constexpr char extra[] = "\x12smartremote-text/5\x12smartremote-text/4";
        const auto skip = choice == Offer::Cursor ? 1 + extra[0] : 0;
        const auto size = sizeof(extra) - 1 - skip;
        CHECK(n > size && !std::memcmp(offers, extra + skip, size));
        *selected = offers + 1;
        *length = offers[0];
        offers += size;
        n -= size;
    }
    constexpr char hevc[] = "\x12smartremote-text/3";
    if (choice == Offer::Hevc || choice == Offer::OldHost || choice == Offer::CursorHevc ||
        choice == Offer::LegacyHevc) {
        CHECK(n > sizeof(hevc) - 1 && std::memcmp(offers, hevc, sizeof(hevc) - 1) == 0);
        if (!cursor) {
            *selected = offers + 1;
            *length = offers[0];
        }
        offers += sizeof(hevc) - 1;
        n -= sizeof(hevc) - 1;
    }
    constexpr char proto[] = "\x12smartremote-text/2\x12smartremote-text/1\x15smartremote-display/1";
    CHECK(n == sizeof(proto) - 1 && std::memcmp(offers, proto, n) == 0);
    if (cursor || choice == Offer::LegacyHevc || choice == Offer::Hevc) return SSL_TLSEXT_ERR_OK;
    if (choice == Offer::Text || choice == Offer::Display) offers += 1 + offers[0];
    if (choice == Offer::Display) offers += 1 + offers[0];
    *selected = offers + 1;
    *length = offers[0];
    return SSL_TLSEXT_ERR_OK;
}

void exchange(Stream &stream, const char *hint, bool display, std::string_view code, Error expected,
              Offer choice = Offer::Display)
{
    Listener listener;
    std::thread server([&] {
        auto fd = accept(listener.fd, nullptr, nullptr);
        CHECK(fd != BadSocket);
        auto ctx = SSL_CTX_new(TLS_server_method());
        CHECK(ctx && SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION));
        CHECK(SSL_CTX_set_cipher_list(ctx, Suite));
        SSL_CTX_set_psk_server_callback(ctx, serverKey);
        if (hint) CHECK(SSL_CTX_use_psk_identity_hint(ctx, hint));
        if (display) SSL_CTX_set_alpn_select_cb(ctx, negotiate, &choice);
        SSL *ssl = SSL_new(ctx);
        CHECK(ssl && SSL_set_fd(ssl, static_cast<int>(fd)));
        const bool connected = SSL_accept(ssl) == 1;
        CHECK(connected == (expected == Error::None));
        if (connected) {
            CHECK(std::strcmp(SSL_get_cipher_name(ssl), Suite) == 0);
            char request{};
            CHECK(SSL_read(ssl, &request, 1) == 1 && request == 'Q');
            CHECK(SSL_write(ssl, "OK", 2) == 2);
            SSL_shutdown(ssl);
        }
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        closesocket(fd);
    });
    std::atomic_bool cancelled = false;
    const bool hevc = choice == Offer::Hevc || choice == Offer::CursorHevc || choice == Offer::LegacyHevc;
    const bool cursor = choice == Offer::Cursor || choice == Offer::CursorHevc;
    stream.offerHevc(hevc || choice == Offer::OldHost);
    stream.offerCursorShape(cursor || choice == Offer::LegacyHevc);
    CHECK(stream.connect(listener.address, code, cancelled) == expected);
    CHECK(stream.displayLimit() == (display && expected == Error::None));
    CHECK(stream.textInput() == (display && expected == Error::None && choice != Offer::Display));
    CHECK(stream.desktopLock() == (display && expected == Error::None
                                   && choice != Offer::Text && choice != Offer::Display));
    CHECK(stream.hevc() == (display && expected == Error::None && hevc));
    CHECK(stream.cursorShape() == (display && expected == Error::None && cursor));
    if (expected == Error::None) {
        std::array<std::uint8_t, 1> byte{};
        CHECK(stream.read(byte) == 0); // Peer is waiting for our request.
        byte[0] = 'Q';
        while (stream.write(byte) == 0) stream.wait(10, true);
        for (char ch : std::string_view("OK")) {
            int n;
            while (!(n = stream.read(byte))) stream.wait(10, false);
            CHECK(n == 1 && byte[0] == ch);
        }
        int n;
        while (!(n = stream.read(byte))) stream.wait(10, false);
        CHECK(n == -1);
    }
    server.join();
    stream.close();
    stream.close();
    CHECK(!stream.displayLimit() && !stream.textInput() && !stream.desktopLock() && !stream.hevc()
          && !stream.cursorShape());
}

// The Android JNI bridge uses these same two sinks and reports decoder
// failures asynchronously. Keep all in-flight pictures on one TLS session.
void hevcFallback()
{
    Listener listener;
    struct State {
        sr_client *client = nullptr;
        std::atomic_int ended = -1;
    } s;
    const sr_callbacks cb{sizeof(sr_callbacks), SR_LAN_ABI, &s,
        [](void *p, uint64_t, int32_t kind, int32_t value) {
            if (kind == SR_ENDED) static_cast<State *>(p)->ended = value;
            if (kind == SR_VIEWING) CHECK(value == SR_DISPLAY); // view-only
        },
        [](void *p, uint64_t session, uint64_t frame, const uint8_t *data, uint32_t n) -> int32_t {
            CHECK(frame == 4 && n == 4 && !std::memcmp(data, "\0\0\1\x67", 4));
            sr_decoded(static_cast<State *>(p)->client, session, frame, 1);
            return 1;
        }
    };
    s.client = sr_create(&cb);
    CHECK(s.client);
    sr_set_hevc_sink(s.client, [](void *p, uint64_t id, uint64_t frame, const uint8_t *data, uint32_t n) -> int32_t {
        CHECK(frame >= 1 && frame <= 3 && n == 5 && !std::memcmp(data, "\0\0\1\x40\1", 5));
        auto *client = static_cast<State *>(p)->client;
        if (frame == 1) sr_decoded(client, id, frame, 1);
        else sr_video_fallback(client, id, frame);
        return 1;
    });
    const auto id = sr_connect_lan(s.client, listener.address.data(), listener.address.size(), Key, sizeof(Key) - 1);
    CHECK(id);
    Socket peer = accept(listener.fd, nullptr, nullptr);
    CHECK(peer != BadSocket);
    auto *ctx = SSL_CTX_new(TLS_server_method());
    CHECK(ctx && SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION));
    CHECK(SSL_CTX_set_cipher_list(ctx, Suite) && SSL_CTX_use_psk_identity_hint(ctx, Identity));
    SSL_CTX_set_psk_server_callback(ctx, serverKey);
    Offer choice = Offer::Hevc;
    SSL_CTX_set_alpn_select_cb(ctx, negotiate, &choice);
    auto *ssl = SSL_new(ctx);
    CHECK(ssl && SSL_set_fd(ssl, static_cast<int>(peer)) && SSL_accept(ssl) == 1);
    constexpr unsigned char first[] = {
        'S','R',2,1,0,0,0,1,0,
        'S','R',2,3,0,0,0,9,'H','E','V','C',0,0,1,0x40,1,
        'S','R',2,3,0,0,0,9,'H','E','V','C',0,0,1,0x40,1,
        'S','R',2,3,0,0,0,9,'H','E','V','C',0,0,1,0x40,1
    };
    CHECK(SSL_write(ssl, first, sizeof(first)) == int(sizeof(first)));
    const auto expect = [&](unsigned char type) {
        unsigned char record[16]{};
        const unsigned char expected[]{'S','R',2,type,0,0,0,0};
        CHECK(SSL_read(ssl, record, sizeof(record)) == 8 && !std::memcmp(record, expected, 8));
    };
    expect(7); // ping
    expect(4); // displayed HEVC
    expect(29); // downgrade before releasing the failed picture's slot
    expect(4);
    expect(4); // in-flight HEVC, no second request
    constexpr unsigned char avc[]{'S','R',2,3,0,0,0,4,0,0,1,0x67};
    CHECK(SSL_write(ssl, avc, sizeof(avc)) == int(sizeof(avc)));
    expect(4);
    sr_destroy(s.client);
    CHECK(s.ended == SR_CANCELLED);
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    closesocket(peer);
}

// Include embedded zeros to catch accidental treatment as text or a 24-byte manual PSK.
constexpr std::array<std::uint8_t, 32> Secret{0xff, 0, 0x80, 37, 19};
constexpr std::array<std::uint8_t, 32> Room{0, 14, 0xfb, 21};

struct Events {
    std::atomic_int phase{0}, ended{-1}, cursor{-1};
    static void event(void *p, uint64_t, int32_t kind, int32_t value)
    {
        auto &e = *static_cast<Events *>(p);
        CHECK(e.ended == -1);
        switch (kind) {
        case SR_ROUTE_READY: CHECK(e.phase++ == 0); break;
        case SR_WAITING: CHECK(e.phase++ == 1); break;
        case SR_VIEWING:
            CHECK(value == (SR_DISPLAY | SR_CONTROL | SR_TEXT));
            CHECK(e.phase++ == 2);
            break;
        case SR_DESKTOP_LOCK:
            CHECK(e.phase++ == (value == 1 ? 4 : 5));
            CHECK(value == 1 || value == 0);
            break;
        case SR_CURSOR_SHAPE:
            CHECK(e.phase == 4 && value == 1);
            e.cursor = value;
            break;
        case SR_ENDED: e.ended = value; break;
        default: CHECK(false);
        }
    }
    static int32_t frame(void *p, uint64_t, uint64_t id, const uint8_t *bytes, uint32_t n)
    {
        auto &e = *static_cast<Events *>(p);
        CHECK(e.phase++ == 3 && id == 1 && n == 1 && bytes[0] == 42);
        return 1;
    }
    void expect(int stage)
    {
        const auto end = std::chrono::steady_clock::now() + 2s;
        while (phase < stage && ended < 0 && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(1ms);
        CHECK(phase == stage && ended == -1);
    }
};

void route(bool relay, bool commit, bool rejectRoom = false)
{
    Listener listener;
    Events events;
    const sr_callbacks cb{sizeof(sr_callbacks), SR_LAN_ABI, &events, Events::event, Events::frame};
    auto *c = sr_create(&cb);
    CHECK(c);
    if (relay) sr_enable_cursor_shape(c);
    CHECK(!sr_connect_route(c, "127.0.0.1", 9, 0, Secret.data(), 32, nullptr, 0));
    CHECK(!sr_connect_route(c, "127.0.0.1", 9, listener.port, Secret.data(), 24, nullptr, 0));
    CHECK(!sr_connect_route(c, "127.0.0.1", 9, listener.port, Secret.data(), 32, Room.data(), 31));
    auto secret = Secret, room = Room;
    const auto id = sr_connect_route(c, "127.0.0.1", 9, listener.port, secret.data(), 32,
                                      relay ? room.data() : nullptr, relay ? 32 : 0);
    CHECK(id);
    secret.fill(0);
    room.fill(0);
    sr_commit_route(c, id); // Too early, TLS cannot have finished yet.
    Socket peer = accept(listener.fd, nullptr, nullptr);
    CHECK(peer != BadSocket);
    if (relay) {
        char nonce[32]{};
        CHECK(send(peer, nonce, 5, 0) == 5);
        std::this_thread::sleep_for(10ms);
        CHECK(send(peer, nonce + 5, 27, 0) == 27);
        char request[69]{};
        int received = 0;
        while (received < 69) {
            const auto n = recv(peer, request + received, 69 - received, 0);
            CHECK(n > 0);
            received += n;
        }
        CHECK(!std::memcmp(request, "SR2/V", 5) && !std::memcmp(request + 5, Room.data(), 32));
        CHECK(!std::memcmp(request + 37, nonce, 32));
        CHECK(send(peer, rejectRoom ? "E" : "S", 1, 0) == 1);
        if (rejectRoom) {
            closesocket(peer);
            for (int i = 0; i < 1000 && events.ended < 0; ++i) std::this_thread::sleep_for(1ms);
            CHECK(events.ended == SR_NETWORK && !events.phase);
            sr_destroy(c);
            return;
        }
    }
    auto ctx = SSL_CTX_new(TLS_server_method());
    CHECK(ctx && SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION));
    CHECK(SSL_CTX_set_cipher_list(ctx, Suite));
    CHECK(SSL_CTX_use_psk_identity_hint(ctx, Identity));
    SSL_CTX_set_psk_server_callback(ctx, [](SSL *, const char *identity, unsigned char *key, unsigned int n) {
        CHECK(identity && !std::strcmp(identity, Identity) && n >= Secret.size());
        std::memcpy(key, Secret.data(), Secret.size());
        return 32U;
    });
    Offer choice = relay ? Offer::Cursor : Offer::Lock;
    SSL_CTX_set_alpn_select_cb(ctx, negotiate, &choice);
    auto ssl = SSL_new(ctx);
    CHECK(ssl && SSL_set_fd(ssl, static_cast<int>(peer)) && SSL_accept(ssl) == 1);
    constexpr unsigned char early[] = {'S','R',2,1,0,0,0,1,1, 'S','R',2,3,0,0,0,1,42};
    CHECK(SSL_write(ssl, early, sizeof(early)) == int(sizeof(early)));
    events.expect(1);
    sr_commit_route(c, id + 1);
    std::this_thread::sleep_for(60ms);
    CHECK(events.phase == 1 && !sr_send_key(c, id, 1, 65, 0));
    constexpr uint8_t line[]{0, 'A', 0x4f, 0x60, 0xd8, 0x3d, 0xde, 0};
    CHECK(!sr_send_text(c, id, line, sizeof(line)));
    if (commit) {
        sr_commit_route(c, id);
        sr_commit_route(c, id);
        events.expect(4);
        CHECK(!sr_send_text(c, id + 1, line, sizeof(line)));
        CHECK(!sr_send_text(c, id, line, sizeof(line) - 2));
        CHECK(sr_send_text(c, id, line, sizeof(line)));
        unsigned char frame[32]{};
        CHECK(SSL_read(ssl, frame, sizeof(frame)) == 8);
        CHECK(!std::memcmp(frame, "SR\x02\x07\0\0\0\0", 8)); // initial ping
        CHECK(SSL_read(ssl, frame, sizeof(frame)) == 8 + int(sizeof(line)));
        CHECK(!std::memcmp(frame, "SR\x02\x15\0\0\0\x08", 8));
        CHECK(!std::memcmp(frame + 8, line, sizeof(line)));
        if (relay) {
            // No video frame or ACK is needed to change a stationary desktop's cursor.
            constexpr unsigned char shape[] = {'S','R',2,32,0,0,0,1,1};
            CHECK(SSL_write(ssl, shape, sizeof(shape)) == int(sizeof(shape)));
        }
        // Keep one TLS session open across lock and unlock on direct and relay routes.
        unsigned char state[] = {'S','R',2,22,0,0,0,1,1};
        CHECK(SSL_write(ssl, state, sizeof(state)) == int(sizeof(state)));
        events.expect(5);
        CHECK(events.cursor == (relay ? 1 : -1));
        CHECK(!sr_send_key(c, id, 1, 65, 0));
        CHECK(!sr_send_text(c, id, line, sizeof(line)));
        state[8] = 0;
        CHECK(SSL_write(ssl, state, sizeof(state)) == int(sizeof(state)));
        events.expect(6);
        CHECK(sr_send_key(c, id, 1, 65, 0));
        sr_pause_input(c, id, 1);
        CHECK(!sr_send_text(c, id, line, sizeof(line)));
    }
    const auto start = std::chrono::steady_clock::now();
    sr_disconnect(c, id);
    sr_commit_route(c, id);
    sr_destroy(c);
    CHECK(std::chrono::steady_clock::now() - start < 1s);
    CHECK(events.ended == SR_CANCELLED && events.phase == (commit ? 6 : 1));
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    closesocket(peer);
}

void deadlines(Stream &stream)
{
    Listener stalled;
    std::atomic_bool cancelled = false;
    std::thread stop([&] {
        auto peer = accept(stalled.fd, nullptr, nullptr);
        CHECK(peer != BadSocket);
        std::this_thread::sleep_for(60ms);
        cancelled = true;
        char buf[2048];
        while (recv(peer, buf, sizeof(buf), 0) > 0) {}
        closesocket(peer);
    });
    auto start = std::chrono::steady_clock::now();
    CHECK(stream.connect(stalled.address, Code, cancelled) == Error::Cancelled);
    stop.join();
    CHECK(std::chrono::steady_clock::now() - start < 1s);
    CHECK(stream.connect(stalled.address, Code, cancelled) == Error::Cancelled);
    cancelled = false;
    start = std::chrono::steady_clock::now();
    CHECK(stream.connect(stalled.address, Code, cancelled) == Error::Timeout);
    auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed >= 8s && elapsed < 10s);

    Listener lan, relay;
    CHECK(stream.connectRoute("8.8.8.8", lan.port, Secret, {}, cancelled) == Error::Invalid);
    CHECK(stream.connectRoute("0.0.0.0", relay.port, Secret, Room, cancelled) == Error::Invalid);
    start = std::chrono::steady_clock::now();
    CHECK(stream.connectRoute("127.0.0.1", lan.port, Secret, {}, cancelled) == Error::Timeout);
    elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed >= 1500ms && elapsed < 3s);
    std::thread cancelRelay([&] {
        std::this_thread::sleep_for(60ms);
        cancelled = true;
    });
    start = std::chrono::steady_clock::now();
    CHECK(stream.connectRoute("127.0.0.1", relay.port, Secret, Room, cancelled) == Error::Cancelled);
    cancelRelay.join();
    CHECK(std::chrono::steady_clock::now() - start < 1s);
}
}

int main()
{
#ifdef _WIN32
    WSADATA wsa{};
    CHECK(!WSAStartup(MAKEWORD(2, 2), &wsa));
#endif
    Stream stream;
    std::atomic_bool cancelled = false;
    for (auto ip : {"", "example.invalid", "127.0.0.2", "127.0.0.1:0", "127.0.0.1:65536",
                    "10.1.2.3:443", "172.32.0.1", "192.169.1.1", "8.8.8.8", "0.0.0.0", "::1"})
        CHECK(stream.connect(ip, Code, cancelled) == Error::Invalid);
    for (auto code : {"", "short", "ABCDEFGHIJKLMNOPQRSTUVWX", "ABCDEFGHJKLMNPQRSTUVWXY0",
                      "ABCDEFGHJKLMNPQRSTUVWXYZ2"})
        CHECK(stream.connect("127.0.0.1", code, cancelled) == Error::Invalid);
    exchange(stream, Identity, true, Code, Error::None, Offer::CursorHevc);
    exchange(stream, Identity, true, Code, Error::None, Offer::Cursor);
    exchange(stream, Identity, true, Code, Error::None, Offer::LegacyHevc);
    exchange(stream, Identity, true, Code, Error::None, Offer::Hevc);
    exchange(stream, Identity, true, Code, Error::None, Offer::OldHost);
    exchange(stream, Identity, true, Code, Error::None, Offer::Lock);
    exchange(stream, Identity, true, Code, Error::None, Offer::Text);
    exchange(stream, Identity, true, Code, Error::None);
    exchange(stream, Identity, false, Key, Error::None);
    exchange(stream, "SmartRemote/1", true, Key, Error::Tls);
    exchange(stream, nullptr, true, Key, Error::Tls);
    exchange(stream, Identity, true, "ABCDEFGHJKLMNPQRSTUVWXY2", Error::Tls);
    hevcFallback();
    route(false, true);
    route(true, true);
    route(false, false);
    route(true, false);
    route(true, false, true);
    deadlines(stream);
#ifdef _WIN32
    WSACleanup();
#endif
}
