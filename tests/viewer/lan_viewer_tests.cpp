#include <sr/lan_viewer.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main()
{
    sr_callbacks callbacks{};
    CHECK(!sr_create(nullptr) && !sr_create(&callbacks));
    std::atomic<int> ended{-1};
    callbacks = {sizeof(sr_callbacks), SR_LAN_ABI, &ended,
        [](void *ctx, uint64_t, int32_t event, int32_t reason) {
            if (event == SR_ENDED) *static_cast<std::atomic<int> *>(ctx) = reason;
        },
        [](void *, uint64_t, uint64_t, const uint8_t *, uint32_t) { return 0; }};
    for (int i = 0; i < 20; ++i) {
        sr_client *client = sr_create(&callbacks);
        CHECK(client);
        CHECK(!sr_connect_lan(client, "", 0, "x", 65));
        const uint8_t key[32]{};
        CHECK(!sr_connect_punch(client, "127.0.0.1", 9, 45875, key, 32, nullptr, 0));
        CHECK(!sr_connect_punch(client, "127.0.0.1", 9, 45875, key, 32, key, 31));
        CHECK(!sr_connect_punch(client, "127.0.0.1", 9, 65536, key, 32, key, 32));
        ended = -1;
        const auto s = sr_connect_lan(client, "127.0.0.1", 9, "invalid", 7);
        CHECK(s && !sr_connect_lan(client, "invalid", 7, "wrong", 5));
        CHECK(!sr_send_pointer(client, s, 1, 0, 0, 0, 0));
        CHECK(!sr_send_key(client, s, 1, 65, 0));
        sr_disconnect(client, s + 1);
        sr_decoded(client, s + 1, 1, 1);
        for (int j = 0; j < 1000 && ended < 0; ++j) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(ended == SR_INVALID);
        sr_disconnect(client, s);
        sr_disconnect(client, s);
        sr_destroy(client);
    }
    sr_destroy(nullptr);
}
