// Unattended, Qt-free client for tests/viewer/host.cpp. Pipe barriers allow
// the host to check the exact wire state before each decode completion.
#include <sr/lan_viewer.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>

namespace {
using namespace std::chrono_literals;

void check(bool ok, int line)
{
    if (!ok) {
        std::fprintf(stderr, "Probe failed at line %d\n", line);
        std::fflush(stderr);
        std::exit(1);
    }
}
#define CHECK(x) check((x), __LINE__)

void signal(const char *marker)
{
    std::puts(marker);
    std::fflush(stdout);
}

void await(const char *marker)
{
    std::string value;
    CHECK((std::cin >> value) && value == marker);
}

struct Events {
    std::mutex mutex;
    std::condition_variable arrived;
    uint64_t sid = 0;
    int waits = 0, grants = 0, latency = -1, blocked = 0, stopped = 0, ends = 0;
    int caps = -1, result = -1;
    uint64_t first = 0, second = 0;

    static void event(void *context, uint64_t id, int32_t kind, int32_t value)
    {
        auto &e = *static_cast<Events *>(context);
        std::lock_guard guard(e.mutex);
        CHECK(!e.ends && (!e.sid || id == e.sid));
        e.sid = id;
        switch (kind) {
        case SR_WAITING: CHECK(++e.waits == 1); break;
        case SR_VIEWING: CHECK(++e.grants == 1 && e.waits); e.caps = value; break;
        case SR_LATENCY: CHECK(value >= 0 && e.grants); e.latency = value; break;
        case SR_INPUT_BLOCKED: CHECK(e.caps & SR_CONTROL); ++e.blocked; break;
        case SR_AUDIO_STOPPED: CHECK(e.caps & SR_AUDIO); ++e.stopped; break;
        case SR_ENDED: ++e.ends; e.result = value; break;
        default: CHECK(false);
        }
        e.arrived.notify_one();
    }

    static int32_t frame(void *context, uint64_t id, uint64_t ticket, const uint8_t *data, uint32_t n)
    {
        auto &e = *static_cast<Events *>(context);
        std::lock_guard guard(e.mutex);
        CHECK(id == e.sid && e.grants && !e.ends && !e.second && ticket && data && n > 4);
        if (!e.first) {
            CHECK(data[0] == 0xff && data[1] == 0xd8);
            e.first = ticket;
        } else {
            CHECK(ticket == e.first + 1 && !data[0] && !data[1] &&
                  (data[2] == 1 || (!data[2] && data[3] == 1)));
            e.second = ticket;
        }
        e.arrived.notify_one();
        return 1;
    }

    template<typename Predicate> void until(Predicate ok)
    {
        std::unique_lock guard(mutex);
        if (!arrived.wait_for(guard, 6s, [&] { return ok() || ends; }) || !ok()) {
            std::fprintf(stderr, "Wait failed, session end=%d\n", result);
            CHECK(false);
        }
    }
};

void reconnect()
{
    Events history[20];
    uint64_t previous = 0;
    for (auto &e : history) {
        std::string ip, code;
        CHECK((std::cin >> ip >> code) && ip.starts_with("127.0.0.1:"));
        sr_callbacks cb{sizeof(sr_callbacks), SR_LAN_ABI, &e, Events::event, Events::frame};
        auto *client = sr_create(&cb);
        CHECK(client);
        const auto id = sr_connect_lan(client, ip.data(), uint32_t(ip.size()), code.data(), uint32_t(code.size()));
        CHECK(id && id != previous);
        e.until([&] { return e.first && e.sid == id && e.caps == (SR_CONTROL | SR_DISPLAY); });
        sr_disconnect(client, previous);
        sr_pause_input(client, previous, 1);
        sr_decoded(client, previous, e.first, 0);
        CHECK(!sr_send_key(client, previous, 1, 66, 0));
        CHECK(sr_send_key(client, id, 1, 65, 0));
        CHECK(sr_send_pointer(client, id, 2, 1, 65535, 65535, 0));
        sr_decoded(client, id, e.first, 1);
        await("STOP");
        sr_disconnect(client, id);
        sr_disconnect(client, id);
        sr_destroy(client);
        CHECK(e.ends == 1 && e.result == SR_CANCELLED);
        previous = id;
    }
    for (const auto &e : history) CHECK(e.ends == 1 && e.grants == 1 && !e.second);
}
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const std::string mode(argv[1]);
    if (mode == "repeat") {
        reconnect();
        return 0;
    }
    const bool control = mode.starts_with("control");
    const bool audio = mode.ends_with("-audio");
    std::string ip, code;
    CHECK((std::cin >> ip >> code) && ip.starts_with("127.0.0.1:"));

    Events e;
    sr_callbacks cb{sizeof(sr_callbacks), SR_LAN_ABI, &e, Events::event, Events::frame};
    auto *client = sr_create(&cb);
    CHECK(client);
    // Offer text/3 to both frozen releases. They must select the legacy
    // display protocol and deliver only the normal JPEG/AVC callbacks.
    sr_set_hevc_sink(client, [](void *, uint64_t, uint64_t, const uint8_t *, uint32_t) -> int32_t {
        CHECK(false);
        return 0;
    });
    const auto id = sr_connect_lan(client, ip.data(), uint32_t(ip.size()), code.data(), uint32_t(code.size()));
    CHECK(id);
    e.until([&] { return e.waits == 1 && e.sid == id; });
    CHECK(!sr_send_key(client, id, 1, 65, 0));
    CHECK(!sr_send_pointer(client, id, 2, 1, 0, 0, 0));
    sr_release_input(client, id);
    signal("READY");
    int expected = SR_CANCELLED;
    if (mode == "deny") {
        expected = SR_DENIED;
    } else if (mode == "cancel") {
        await("CANCEL");
        sr_disconnect(client, id);
    } else {
        const int caps = SR_DISPLAY | (control ? SR_CONTROL : 0) | (audio ? SR_AUDIO : 0);
        e.until([&] { return e.first && e.caps == caps; });
        constexpr uint8_t text[]{0, 'a'};
        CHECK(!sr_send_text(client, id, text, sizeof(text))); // frozen legacy hosts
        sr_disconnect(client, id + 1);
        sr_decoded(client, id + 1, e.first, 1);
        CHECK(!sr_send_key(client, id + 1, 1, 65, 0));
        CHECK(!sr_send_pointer(client, id, 1, 0, -1, 65535, 0));
        sr_display_limit(client, id, 640, 360);
        CHECK(sr_send_pointer(client, id, 2, 1, 0, 0, 0) == control);
        CHECK(sr_send_pointer(client, id, 1, 0, 65535, 0, 0) == control);
        CHECK(sr_send_pointer(client, id, 3, 1, 65535, 65535, 0) == control);
        CHECK(sr_send_pointer(client, id, 4, 0, 0, 65535, -120) == control);
        CHECK(sr_send_key(client, id, 1, 65, 0) == control);
        CHECK(sr_send_pointer(client, id, 2, 2, 0, 65535, 0) == control);
        signal("FIRST");
        await("ACK1");
        sr_pause_input(client, id, 1);
        CHECK(!sr_send_key(client, id, 1, 65, 0));
        CHECK(!sr_send_pointer(client, id, 2, 1, 65535, 65535, 0));
        if (mode == "decode-fail") {
            sr_decoded(client, id, e.first, 0);
            expected = SR_DECODE;
        } else {
            sr_decoded(client, id, e.first, 1);
            e.until([&] { return e.second && e.stopped == int(audio) && e.latency >= 0; });
            sr_pause_input(client, id, 0);
            CHECK(sr_send_key(client, id, 1, 17, 0) == control);
            CHECK(sr_send_key(client, id, 1, 67, 0) == control);
            CHECK(sr_send_key(client, id, 0, 67, 0) == control);
            CHECK(sr_send_key(client, id, 0, 17, 0) == control);
            CHECK(sr_send_key(client, id, 1, 66, 0) == control);
            signal("SECOND");
            await("ACK2");
            sr_decoded(client, id, e.second, 1);
            if (control) {
                e.until([&] { return e.blocked == 1; });
                CHECK(!sr_send_pointer(client, id, 2, 1, 0, 0, 0));
                CHECK(!sr_send_key(client, id, 1, 65, 0));
                signal("BLOCKED");
            }
            await("DONE");
            sr_disconnect(client, id);
        }
    }
    e.until([&] { return e.ends == 1; });
    CHECK(!sr_send_key(client, id, 1, 65, 0));
    sr_disconnect(client, id);
    sr_destroy(client);
    CHECK(e.ends == 1 && e.result == expected);
    if (mode == "cancel" || mode == "deny") CHECK(!e.grants && !e.first);
    return 0;
}
