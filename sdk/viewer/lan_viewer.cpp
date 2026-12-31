#include <sr/lan_viewer.h>
#include <sr/viewer_role.h>
#include <sr/ima.h>
#include <lan_stream.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <algorithm>
#include <string>
#include <vector>
#include <variant>
#include <mutex>
#include <thread>

using namespace sr;
using wire::Input;
using wire::Type;
using sr::viewer::Viewer;
using Action = Viewer::Action;

namespace {
std::atomic_uint64_t nextSession{1};

struct Route {
    uint16_t port = 0;
    enum Kind { Lan, Relay, Punch } kind = Lan;
    std::array<uint8_t, 32> secret{}, token{};
    ~Route()
    {
        for (volatile uint8_t &b : secret) b = 0;
        for (volatile uint8_t &b : token) b = 0;
    }
};

std::int64_t now()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int reason(lan::Error error)
{
    switch (error) {
    case lan::Error::Invalid: return SR_INVALID;
    case lan::Error::Permission: return SR_PERMISSION;
    case lan::Error::Tls: return SR_TLS;
    case lan::Error::Timeout: return SR_TIMEOUT;
    case lan::Error::Cancelled: return SR_CANCELLED;
    case lan::Error::Closed: return SR_CLOSED;
    default: return SR_NETWORK;
    }
}

// A viewer never opens the file. Validate the offer envelope, echo only its
// transaction ID and tolerate a simultaneous sender cancellation.
bool fileMessage(wire::Bytes bytes, std::array<uint8_t, 9> &cancel)
{
    constexpr uint8_t offer = 1, cancelled = 7;
    if (bytes.size() < 9 || std::all_of(bytes.begin() + 1, bytes.begin() + 9,
                                        [](auto b) { return b == 0; })) return false;
    if (bytes[0] == cancelled)
        return bytes.size() == 9 && std::equal(bytes.begin(), bytes.end(), cancel.begin());
    if (bytes[0] != offer || bytes.size() < 18 || bytes.size() > 17 + 3 * 255) return false;
    uint64_t length = 0;
    for (auto b : bytes.subspan(9, 8)) length = (length << 8) | b;
    if (length > 2147483648ULL || std::equal(bytes.begin() + 1, bytes.begin() + 9, cancel.begin() + 1))
        return false;
    std::copy_n(bytes.begin(), 9, cancel.begin());
    cancel[0] = cancelled;
    return true;
}
}

struct sr_client {
    explicit sr_client(sr_callbacks callbacks) : cb(callbacks) {}
    const sr_callbacks cb;
    sr_audio_sink audio = nullptr;
    sr_frame_sink hevc = nullptr;
    const uint64_t id = nextSession++;
    std::thread worker;
    std::atomic_bool cancelled{false};
    std::atomic_int failure{0};

    // Bounded mailbox. The worker alone owns the TLS connection and Viewer.
    // Closing the input gate also retires all not-yet-written operations.
    std::mutex lock;
    std::condition_variable routeChanged;
    bool routeReady = false, committed = false;
    bool control = false, paused = false, release = false, display = false;
    int64_t blockedUntil = 0;
    bool textInput = false, desktopLocked = false;
    using Text = std::vector<uint8_t>;
    std::array<std::variant<Input, Text>, 128> inputs{};
    size_t head = 0, count = 0;
    enum class Result { Decoded, Fallback, Failed };
    struct Completion { uint64_t frame; Result result; };
    std::array<Completion, session::StreamControl::MaxFrames> decoded{};
    size_t completed = 0;
    std::optional<wire::DisplaySize> limit;

    void complete(uint64_t session, uint64_t frame, Result result)
    {
        if (id != session || cancelled) return;
        std::lock_guard guard(lock);
        if (result == Result::Failed || !frame || completed == decoded.size()) failure = SR_DECODE;
        else decoded[completed++] = {frame, result};
    }

    bool allowed() const { return control && !desktopLocked && !paused && !cancelled && now() >= blockedUntil; }
    void fence()
    {
        while (count) inputs[(head + --count) % inputs.size()] = Input{};
        if (control) release = true;
    }

    bool input(Input value)
    {
        std::lock_guard guard(lock);
        if (!allowed() || !wire::decodeInput(wire::encodeInput(value))) return false;
        if (value.action == Input::Move && count) {
            auto &last = inputs[(head + count - 1) % inputs.size()];
            if (const auto *event = std::get_if<Input>(&last); event && event->action == Input::Move) {
                last = value;
                return true;
            }
        }
        if (count == inputs.size()) {
            fence();
            failure = SR_OVERLOAD;
            return false;
        }
        inputs[(head + count++) % inputs.size()] = value;
        return true;
    }

    lan::Stream stream;
    Viewer viewer;
    // Worker-only. A ticket cannot wrap this ring until it has been acknowledged.
    std::array<bool, session::StreamControl::MaxFrames> hevcFrames{};
    bool fallbackSent = false;
    std::array<uint8_t, 9> cancel{};

    // Outbound SR/2 messages here fit a single TLS record. Never queue
    // unlimited output or retry a stale gesture after a stalled write.
    bool send(Type type, wire::Bytes payload = {})
    {
        std::array<uint8_t, wire::HeaderSize + wire::MaxTextBytes> bytes;
        const auto header = wire::encodeHeader(type, payload.size());
        if (!header || payload.size() > wire::MaxTextBytes) return false;
        std::copy(header->begin(), header->end(), bytes.begin());
        std::copy(payload.begin(), payload.end(), bytes.begin() + wire::HeaderSize);
        const auto length = wire::HeaderSize + payload.size();
        // A short or blocked write terminates the session. Continuing with
        // another record would violate OpenSSL's write-retry contract.
        return stream.write({bytes.data(), length}) == int(length);
    }

    int flush()
    {
        std::lock_guard guard(lock);
        if (release) {
            release = false;
            if (viewer.canRelease() && !send(Type::Release)) return SR_NETWORK;
        }
        if (limit) {
            const auto bytes = viewer.requestDisplay(*limit);
            limit.reset();
            if (bytes && !send(Type::DisplayLimit, *bytes)) return SR_NETWORK;
        }
        for (size_t i = 0; i < completed; ++i) {
            const auto [frame, result] = decoded[i];
            if (!viewer.decoded(frame, now())) return SR_DECODE;
            if (result == Result::Fallback) {
                if (!hevcFrames[frame % hevcFrames.size()]) return SR_DECODE;
                if (!fallbackSent && !send(Type::VideoFallback)) return SR_NETWORK;
                fallbackSent = true;
            }
            if (!send(Type::FrameAck)) return SR_NETWORK;
        }
        completed = 0;
        while (count && allowed()) {
            auto &entry = inputs[head];
            if (auto *text = std::get_if<Text>(&entry)) {
                if (!viewer.canSendText(*text, paused)) return SR_PROTOCOL;
                if (!send(Type::Text, *text)) return SR_NETWORK;
                entry = Input{};
            } else {
                const auto bytes = viewer.input(std::get<Input>(entry), paused);
                if (!bytes) return SR_PROTOCOL;
                if (!send(Type::Input, *bytes)) return SR_NETWORK;
            }
            head = (head + 1) % inputs.size();
            --count;
        }
        return 0;
    }

    void event(int kind, int value = 0) const { cb.event(cb.context, id, kind, value); }

    int receive(wire::Message message)
    {
        auto bytes = message.payload;
        const auto received = viewer.receive(message, now());
        switch (received.action) {
        case Action::Deny: return SR_DENIED;
        case Action::Grant:
            {
                std::lock_guard guard(lock);
                if (cancelled) return SR_CLOSED;
                control = viewer.control();
                display = viewer.displayNegotiated();
                textInput = viewer.textNegotiated();
            }
            event(SR_VIEWING, (viewer.control() ? SR_CONTROL : 0) | (viewer.audio() ? SR_AUDIO : 0)
                              | (display ? SR_DISPLAY : 0) | (textInput ? SR_TEXT : 0));
            break;
        case Action::Frame: {
            const auto frame = viewer.latestFrame();
            hevcFrames[frame % hevcFrames.size()] = received.hevc;
            const auto sink = received.hevc ? hevc : cb.frame;
            if (received.hevc) bytes = bytes.subspan(wire::HevcPrefix.size());
            if (!sink || !sink(cb.context, id, frame, bytes.data(), uint32_t(bytes.size()))) return SR_DECODE;
            break;
        }
        case Action::Pong: event(SR_LATENCY, viewer.latency()); break;
        case Action::CursorShape: event(SR_CURSOR_SHAPE, bytes[0]); break;
        case Action::DesktopLock: {
            const bool locked = viewer.desktopLocked();
            {
                std::lock_guard guard(lock);
                // Also retire in-flight UI callbacks when returning to the desktop.
                fence();
                desktopLocked = locked;
            }
            event(SR_DESKTOP_LOCK, locked ? 1 : 0);
            break;
        }
        case Action::InputBlocked:
            {
                std::lock_guard guard(lock);
                fence();
                blockedUntil = now() + 1500;
            }
            event(SR_INPUT_BLOCKED, 1500);
            break;
        case Action::Audio:
            if (audio && !viewer.desktopLocked()) {
                ima::Pcm pcm;
                if (!ima::decode(bytes, pcm)) return SR_PROTOCOL;
                audio(cb.context, id, pcm.data(), uint32_t(pcm.size()));
            }
            break;
        case Action::AudioStopped: event(SR_AUDIO_STOPPED); break;
        case Action::File:
            if (!fileMessage(bytes, cancel)) return SR_PROTOCOL;
            if (bytes.front() == 1 && !send(Type::File, cancel)) return SR_NETWORK;
            break;
        default: return SR_PROTOCOL;
        }
        return 0;
    }

    int loop(const std::string &ip, std::string &code, std::unique_ptr<Route> route)
    {
        viewer.begin(now(), bool(route));
        stream.offerHevc(hevc != nullptr);
        if (route) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(Viewer::RouteMs);
            const auto status = route->kind == Route::Punch
                ? stream.connectPunch(ip, route->port, route->secret, route->token, cancelled)
                : stream.connectRoute(ip, route->port, route->secret,
                    route->kind == Route::Relay ? wire::Bytes(route->token) : wire::Bytes{}, cancelled);
            route.reset();
            if (status != lan::Error::None) return reason(status);
            {
                std::lock_guard guard(lock);
                if (cancelled) return SR_CANCELLED;
                routeReady = true;
            }
            // A peer may already have sent Grant. Leave encrypted/application
            // data untouched until the Hub selects this exact attempt.
            event(SR_ROUTE_READY);
            std::unique_lock guard(lock);
            const bool awakened = routeChanged.wait_until(guard, deadline, [&] { return committed || cancelled; });
            routeReady = false;
            if (!awakened || viewer.tick(now()) != Viewer::Timer::None) return SR_TIMEOUT;
        } else {
            const auto status = stream.connect(ip, code, cancelled);
            std::fill(code.begin(), code.end(), '\0');
            if (status != lan::Error::None) return reason(status);
        }
        if (cancelled || !viewer.connected(now(), {.displayLimit = stream.displayLimit(),
                                                   .text = stream.textInput(),
                                                   .desktopLock = stream.desktopLock(),
                                                   .hevc = stream.hevc(),
                                                   .cursorShape = stream.cursorShape()})) return SR_CLOSED;
        event(SR_WAITING);
        std::vector<uint8_t> buffer;
        std::array<uint8_t, 32768> block;
        while (!cancelled) {
            if (const int err = failure.load()) return err;
            switch (viewer.tick(now())) {
            case Viewer::Timer::None: break;
            case Viewer::Timer::Ping:
                if (!send(Type::Ping)) return SR_NETWORK;
                break;
            default: return SR_TIMEOUT;
            }
            if (const int err = flush()) return err;
            const int n = stream.read(block);
            if (n < 0) return SR_CLOSED;
            if (n == 0) {
                stream.wait(8, false);
                continue;
            }
            buffer.insert(buffer.end(), block.begin(), block.begin() + n);
            wire::Bytes unread(buffer);
            wire::Message message{};
            while (!unread.empty() && !cancelled) {
                const auto result = wire::take(unread, message);
                if (result == wire::Result::Invalid) return SR_PROTOCOL;
                if (result == wire::Result::NeedMore) break;
                if (const int err = receive(message)) return err;
            }
            if (unread.size() > wire::MaxFrame + wire::HeaderSize) return SR_PROTOCOL;
            buffer.erase(buffer.begin(), buffer.end() - unread.size());
        }
        return SR_CANCELLED;
    }

    void run(std::string ip, std::string code, std::unique_ptr<Route> route)
    {
        int result = SR_INTERNAL;
        try {
            result = loop(ip, code, std::move(route));
            if ((result == SR_NETWORK || result == SR_CLOSED || result == SR_TIMEOUT) && stream.punchLost())
                result = SR_PUNCH_LOST;
            if (viewer.canRelease() && result != SR_NETWORK && result != SR_CLOSED && result != SR_PUNCH_LOST)
                send(Type::Release);
        } catch (...) { result = SR_INTERNAL; }
        viewer.stop();
        {
            std::lock_guard guard(lock);
            control = display = textInput = false;
            count = 0;
        }
        stream.close();
        try { event(SR_ENDED, cancelled ? SR_CANCELLED : result); } catch (...) {}
    }
};

static uint64_t connectRouted(sr_client *c, const char *ip, uint32_t n, int32_t port,
                              const uint8_t *secret, uint32_t secretLength,
                              const uint8_t *token, uint32_t tokenLength, Route::Kind kind)
{
    if (!c || c->worker.joinable() || !ip || !n || n > 15 || port < 1 || port > 65535 ||
        !secret || secretLength != 32 || (kind != Route::Lan && (!token || tokenLength != 32))) return 0;
    try {
        auto route = std::make_unique<Route>();
        route->port = uint16_t(port);
        route->kind = kind;
        std::copy_n(secret, secretLength, route->secret.begin());
        if (tokenLength) std::copy_n(token, tokenLength, route->token.begin());
        c->worker = std::thread(&sr_client::run, c, std::string(ip, n), std::string{}, std::move(route));
        return c->id;
    } catch (...) { return 0; }
}

extern "C" {
void sr_set_audio_sink(sr_client *c, sr_audio_sink audio)
{
    if (c && !c->worker.joinable()) c->audio = audio;
}

void sr_set_hevc_sink(sr_client *c, sr_frame_sink sink)
{
    if (c && !c->worker.joinable()) c->hevc = sink;
}

void sr_enable_cursor_shape(sr_client *c)
{
    if (c && !c->worker.joinable()) c->stream.offerCursorShape(true);
}

sr_client *sr_create(const sr_callbacks *cb)
{
    if (!cb || cb->size < sizeof(sr_callbacks) || cb->version != SR_LAN_ABI || !cb->event || !cb->frame)
        return nullptr;
    try { return new sr_client(*cb); } catch (...) { return nullptr; }
}

uint64_t sr_connect_lan(sr_client *c, const char *ip, uint32_t n, const char *code, uint32_t m)
{
    if (!c || c->worker.joinable() || !ip || !code || n > 64 || m > 64) return 0;
    try {
        c->worker = std::thread(&sr_client::run, c, std::string(ip, n), std::string(code, m), nullptr);
        return c->id;
    } catch (...) { return 0; }
}

uint64_t sr_connect_route(sr_client *c, const char *ip, uint32_t n, int32_t port,
                          const uint8_t *secret, uint32_t secretLength, const uint8_t *room, uint32_t roomLength)
{
    return connectRouted(c, ip, n, port, secret, secretLength, room, roomLength,
                         roomLength ? Route::Relay : Route::Lan);
}

uint64_t sr_connect_punch(sr_client *c, const char *ip, uint32_t n, int32_t port,
                          const uint8_t *secret, uint32_t secretLength, const uint8_t *key, uint32_t keyLength)
{
    return connectRouted(c, ip, n, port, secret, secretLength, key, keyLength, Route::Punch);
}

void sr_commit_route(sr_client *c, uint64_t id)
{
    if (!c || c->id != id) return;
    std::lock_guard guard(c->lock);
    if (!c->routeReady || c->cancelled || c->committed) return;
    c->committed = true;
    c->routeChanged.notify_one();
}

void sr_disconnect(sr_client *c, uint64_t id)
{
    if (!c || c->id != id) return;
    std::lock_guard guard(c->lock);
    c->cancelled = true;
    c->routeChanged.notify_one();
}

void sr_destroy(sr_client *c)
{
    if (!c) return;
    sr_disconnect(c, c->id);
    if (c->worker.joinable()) c->worker.join();
    delete c;
}

int32_t sr_send_pointer(sr_client *c, uint64_t id, int32_t action, int32_t button,
                        int32_t x, int32_t y, int32_t wheel)
{
    if (!c || c->id != id || action < 1 || action > 4 || button < 0 || button > 3 ||
        x < 0 || y < 0 || x > 65535 || y > 65535 || wheel < -2400 || wheel > 2400) return 0;
    return c->input({Input::Action(action), uint8_t(button), uint16_t(x), uint16_t(y), int16_t(wheel)});
}

int32_t sr_send_key(sr_client *c, uint64_t id, int32_t down, int32_t key, int32_t extended)
{
    if (!c || c->id != id || key < 8 || key > 254 || (down != 0 && down != 1) ||
        (extended != 0 && extended != 1)) return 0;
    return c->input({down ? Input::KeyDown : Input::KeyUp, uint8_t(key), 0, 0, int16_t(extended)});
}

int32_t sr_send_text(sr_client *c, uint64_t id, const uint8_t *bytes, uint32_t length)
{
    if (!c || c->id != id || !bytes || !wire::validText({bytes, length})) return 0;
    std::lock_guard guard(c->lock);
    if (!c->allowed() || !c->textInput || c->count == c->inputs.size()) return 0;
    try {
        c->inputs[(c->head + c->count) % c->inputs.size()] = sr_client::Text(bytes, bytes + length);
        ++c->count;
        return 1;
    } catch (...) { return 0; }
}

void sr_pause_input(sr_client *c, uint64_t id, int32_t paused)
{
    if (!c || c->id != id) return;
    std::lock_guard guard(c->lock);
    if (paused && !c->paused) c->fence();
    c->paused = paused != 0;
}

void sr_release_input(sr_client *c, uint64_t id)
{
    if (!c || c->id != id) return;
    std::lock_guard guard(c->lock);
    c->fence();
}

void sr_display_limit(sr_client *c, uint64_t id, int32_t width, int32_t height)
{
    if (!c || c->id != id || !wire::encodeDisplayLimit({width, height})) return;
    std::lock_guard guard(c->lock);
    if (c->display && !c->cancelled) c->limit = {width, height};
}

void sr_decoded(sr_client *c, uint64_t id, uint64_t frame, int32_t success)
{
    if (c) c->complete(id, frame, success ? sr_client::Result::Decoded : sr_client::Result::Failed);
}

void sr_video_fallback(sr_client *c, uint64_t id, uint64_t frame)
{
    if (c) c->complete(id, frame, sr_client::Result::Fallback);
}
}
