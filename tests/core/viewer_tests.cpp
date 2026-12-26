#include <sr/viewer.h>
#include "check.h"
#include <iostream>

using sr::session::Viewer;
using sr::wire::Type;
using Phase = Viewer::Phase;
using Timer = Viewer::Timer;

namespace {
constexpr std::uint8_t frame[]{1, 0, 2};
constexpr std::uint8_t input[8]{1};
constexpr std::uint8_t version[]{1, '0', '.', '1', '.', '2'};

void waiting(Viewer &v, Viewer::Options options = {})
{
    v.begin(0, false);
    CHECK(!v.control() && !v.audio() && v.phase() == Phase::Connecting);
    CHECK(v.connected(10, options) && v.phase() == Phase::Waiting);
    CHECK(!v.canSendInput(false) && !v.decoded(1, 11));
}

bool grant(Viewer &v, std::uint8_t flags)
{
    return v.receive({Type::Grant, {&flags, 1}}, 20);
}

void permissions()
{
    Viewer v;
    CHECK(!v.connected(0, {}) && !grant(v, 1));
    waiting(v);
    CHECK(v.receive({Type::Deny, {}}, 20) && v.phase() == Phase::Idle);
    waiting(v);
    CHECK(!v.receive({Type::Frame, frame}, 11) && v.phase() == Phase::Idle);
    waiting(v);
    CHECK(!v.receive({Type::Input, input}, 12));
    waiting(v);
    CHECK(!grant(v, 4) && v.phase() == Phase::Idle);
    waiting(v, {true, true, true});
    CHECK(!grant(v, 2)); // update reconnect must retain control
    for (int flags = 0; flags <= 3; ++flags) {
        waiting(v);
        CHECK(grant(v, flags) && v.phase() == Phase::Viewing);
        CHECK(v.control() == bool(flags & 1) && v.audio() == bool(flags & 2));
        CHECK(!v.canSendInput(true) && v.canSendInput(false) == v.control());
        CHECK(!grant(v, 1) && !v.control() && !v.audio());
    }
    waiting(v);
    CHECK(grant(v, 0) && !v.receive({Type::InputBlocked, {}}, 40));
    waiting(v);
    CHECK(grant(v, 1) && v.receive({Type::InputBlocked, {}}, 40));
    CHECK(!v.receive({Type::HostVersion, version}, 41));
    waiting(v, {true, true, false});
    CHECK(grant(v, 1) && v.receive({Type::HostVersion, version}, 41));
    CHECK(!v.receive({Type::Input, input}, 42));
    std::uint8_t audio[sr::wire::AudioBytes]{};
    waiting(v);
    CHECK(grant(v, 0) && !v.receive({Type::Audio, audio}, 21));
    waiting(v);
    CHECK(grant(v, 2) && v.receive({Type::Audio, audio}, 21));
    CHECK(v.receive({Type::AudioStopped, {}}, 22) && !v.audio());
    CHECK(!v.receive({Type::Audio, audio}, 23));
    waiting(v);
    audio[5] = 89;
    CHECK(grant(v, 3) && !v.receive({Type::Audio, audio}, 25));
    CHECK(!v.control() && !v.audio());
}

void timers()
{
    Viewer v;
    v.begin(123, false);
    CHECK(v.tick(8123) == Timer::None && v.tick(8124) == Timer::ConnectTimeout);
    CHECK(!v.connected(8125, {}) && v.phase() == Phase::Idle);
    v.begin(200, true);
    CHECK(v.tick(35199) == Timer::None && v.tick(35200) == Timer::ConnectTimeout);
    waiting(v);
    CHECK(v.tick(36009) == Timer::None && v.tick(36010) == Timer::WaitTimeout);
    CHECK(!grant(v, 3));
    waiting(v);
    CHECK(grant(v, 3));
    CHECK(v.tick(20) == Timer::Ping);
    CHECK(v.receive({Type::Pong, {}}, 120) && v.latency() == 100);
    CHECK(v.tick(2019) == Timer::None && v.tick(2020) == Timer::Ping);
    CHECK(v.tick(4020) == Timer::None); // never two outstanding pings
    CHECK(v.tick(10120) == Timer::None && v.tick(10121) == Timer::Unresponsive);
    CHECK(v.phase() == Phase::Idle && v.latency() == -1 && !v.control());
    CHECK(v.tick(20000) == Timer::None);
    waiting(v);
    CHECK(grant(v, 0) && !v.receive({Type::Pong, {}}, 22));
}

void decodeQueue()
{
    Viewer v;
    waiting(v);
    CHECK(grant(v, 1) && v.receive({Type::Frame, frame}, 25));
    const auto stale = v.latestFrame();
    v.stop();
    v.stop();
    CHECK(!v.decoded(stale, 27));
    waiting(v);
    CHECK(grant(v, 0) && v.receive({Type::Frame, frame}, 25));
    const auto first = v.latestFrame();
    CHECK(!v.decoded(stale, 26));
    CHECK(v.receive({Type::Frame, frame}, 27));
    const auto second = v.latestFrame();
    CHECK(!v.decoded(second, 28) && v.oldestFrame() == first);
    CHECK(v.decoded(first, 29) && !v.decoded(first, 30));
    CHECK(v.decoded(second, 31) && !v.oldestFrame());
    CHECK(!v.canSendInput(false));
    for (int i = 0; i < sr::session::StreamControl::MaxFrames; ++i)
        CHECK(v.receive({Type::Frame, frame}, 32 + i));
    CHECK(!v.receive({Type::Frame, frame}, 50) && v.phase() == Phase::Idle);
    waiting(v);
    CHECK(grant(v, 1) && v.receive({Type::Frame, frame}, 29));
    CHECK(v.tick(100) == Timer::Ping && v.receive({Type::Pong, {}}, 110));
    CHECK(v.tick(10029) == Timer::Ping && v.tick(10030) == Timer::Unresponsive);
    CHECK(!v.control() && !v.oldestFrame());
}
}

int main()
try {
    permissions();
    timers();
    decodeQueue();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
