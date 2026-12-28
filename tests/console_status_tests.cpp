#include "console/console_status.h"
#include <cstdio>

// Read-only status decisions with synthetic IDs. No running service needed.
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "check failed: %s\n", #expr); return 1; } } while (0)

int main()
{
    using namespace sr::console;
    using namespace sr::console::detail;
    CHECK(fromWts({1, 4, WTSActive, 0}, 4) == State::Locked);
    CHECK(fromWts({1, 4, WTSActive, 1}, 4) == State::Unlocked);
    CHECK(fromWts({1, 4, WTSActive, -1}, 4) == State::Unknown);
    CHECK(fromWts({1, 4, WTSDisconnected, 1}, 4) == State::Disconnected);
    CHECK(fromWts({2, 4, WTSActive, 1}, 4) == State::Unknown);
    CHECK(fromWts({1, 4, WTSActive, 1}, 7) == State::Unknown);
    CHECK(observedState(NoConsole, 4, WTS_SESSION_UNLOCK, State::Unlocked) == State::Disconnected);
    CHECK(observedState(4, 4, WTS_SESSION_LOCK, State::Unlocked) == State::Locked);
    CHECK(observedState(4, 4, WTS_SESSION_UNLOCK, State::Unknown) == State::Unknown);
    CHECK(observedState(4, 4, WTS_SESSION_UNLOCK, State::Locked) == State::Locked);
    CHECK(observedState(4, 7, WTS_SESSION_LOCK, State::Unlocked) == State::Unlocked);
    CHECK(observedState(4, 4, WTS_SESSION_LOGOFF, State::Unlocked) == State::Disconnected);
    CHECK(observedState(4, 4, WTS_REMOTE_CONNECT, State::Unlocked) == State::Disconnected);
    CHECK(observedState(4, 4, WTS_CONSOLE_DISCONNECT, State::Unlocked) == State::Disconnected);

    // A late disconnect can arrive with no physical console or after a switch.
    // Both the previous console's events and the new console's events count.
    for (const DWORD code : {WTS_SESSION_LOGON, WTS_SESSION_LOGOFF,
                             WTS_CONSOLE_DISCONNECT, WTS_CONSOLE_CONNECT,
                             WTS_REMOTE_CONNECT, WTS_REMOTE_DISCONNECT}) {
        CHECK(breaksContinuity(code, 4, 4, NoConsole));
        CHECK(breaksContinuity(code, 4, 4, 5));
        CHECK(breaksContinuity(code, 5, 4, 5));
        CHECK(!breaksContinuity(code, 6, 4, 5));
        CHECK(!breaksContinuity(code, 0, 0, 0));
        CHECK(!breaksContinuity(code, NoConsole, 4, NoConsole));
    }
    CHECK(!breaksContinuity(WTS_SESSION_LOCK, 4, 4, 4));
    CHECK(!breaksContinuity(WTS_SESSION_UNLOCK, 4, 4, 4));
    CHECK(!breaksContinuity(0, 4, 4, 4));
    CHECK(breaksPowerContinuity(PBT_APMSUSPEND));
    CHECK(breaksPowerContinuity(PBT_APMRESUMEAUTOMATIC));
    CHECK(breaksPowerContinuity(PBT_APMRESUMESUSPEND));
    CHECK(!breaksPowerContinuity(PBT_APMPOWERSTATUSCHANGE));

    Shared page{};
    Snapshot copy{};
    CHECK(!load(&page, copy));
    page.sequence = 1;
    CHECK(!load(&page, copy));
    page.value = {Version, 7, 100, 4, State::Unlocked};
    page.sequence = 2;
    CHECK(load(&page, copy));
    CHECK(validate(copy, 7, 101, 4, 4) == State::Unlocked);
    CHECK(validate(copy, 0, 101, 4, 4) == State::Unavailable);
    CHECK(validate(copy, 8, 101, 4, 4) == State::Unavailable);
    CHECK(validate(copy, 7, 99, 4, 4) == State::Unavailable);
    CHECK(validate(copy, 7, 101 + MaxAgeMs, 4, 4) == State::Unavailable);
    CHECK(validate(copy, 7, 101, 4, NoConsole) == State::Disconnected);
    CHECK(validate(copy, 7, 101, 5, 4) == State::Disconnected);
    CHECK(validate(copy, 7, 101, 4, 5) == State::Disconnected);
    CHECK(validate(copy, 7, 101, 5, 5) == State::Disconnected);
    copy.version = Version + 1;
    CHECK(validate(copy, 7, 101, 4, 4) == State::Unavailable);
    copy = page.value;
    copy.state = static_cast<State>(99);
    CHECK(validate(copy, 7, 101, 4, 4) == State::Unavailable);

    // Old clients still see the original snapshot at offset 8. The converse
    // must not expose stale identity data after reading a legacy page.
    Extended current{{2, ContinuityVersion, page.value}, {4000, 1}};
    Snapshot oldReader{};
    std::memcpy(&oldReader, reinterpret_cast<const unsigned char *>(&current) + 8, sizeof(oldReader));
    CHECK(validate(oldReader, 7, 101, 4, 4) == State::Unlocked);
    Continuity identity{};
    CHECK(load(&current.prefix, copy, identity, &current.continuity));
    CHECK(identity.instance == 4000 && identity.boundary == 1);
    CHECK(load(&page, copy, identity, nullptr));
    CHECK(!identity.instance && !identity.boundary);
    CHECK(load(&page, copy, identity, &current.continuity));
    CHECK(!identity.instance && !identity.boundary);
    CHECK(!load(&current.prefix, copy, identity, nullptr));
    current.prefix.sequence = 3;
    CHECK(!load(&current.prefix, copy, identity, &current.continuity));
    current.prefix.sequence = 4;
    current.continuity.instance = 0;
    CHECK(!load(&current.prefix, copy, identity, &current.continuity));
    current.continuity = {5000, 0};
    CHECK(!load(&current.prefix, copy, identity, &current.continuity));
    current.continuity = {5000, 2};
    current.prefix.extension = ContinuityVersion + 1;
    CHECK(!load(&current.prefix, copy, identity, &current.continuity));
    current.prefix.extension = ContinuityVersion;
    CHECK(load(&current.prefix, copy, identity, &current.continuity));
    CHECK(identity.instance == 5000 && identity.boundary == 2);

    CHECK(combine(State::Unknown, State::Unlocked) == State::Unlocked);
    CHECK(combine(State::Unknown, State::Unknown) == State::Unknown);
    CHECK(combine(State::Unlocked, State::Unknown) == State::Unknown);
    CHECK(combine(State::Locked, State::Unlocked) == State::Locked);
    CHECK(combine(State::Unlocked, State::Locked) == State::Locked);
    CHECK(combine(State::Disconnected, State::Unlocked) == State::Disconnected);
    CHECK(combine(State::Unavailable, State::Unlocked) == State::Unavailable);
    CHECK(combine(State::Absent, State::Unlocked) == State::Absent);
    CHECK(combine(State::Unknown, State::Locked) == State::Locked);
    CHECK(combine(State::Unlocked, State::Disconnected) == State::Disconnected);
    CHECK(combine(State::Unlocked, State::Unlocked) == State::Unlocked);
    CHECK(observedState(4, 4, WTS_SESSION_LOGON, State::Unknown) == State::Unknown);
    CHECK(observedState(4, 4, WTS_SESSION_LOCK, State::Disconnected) == State::Disconnected);
    CHECK(observedState(4, 0, 0, State::Unlocked) == State::Unlocked);

    // Exhaust all monitor, WTS, notification and input-desktop combinations.
    // Neither a failed OpenInputDesktop nor a pending lock is a verified lock.
    constexpr State states[]{State::Absent, State::Unavailable, State::Unknown,
                             State::Locked, State::Unlocked, State::Disconnected};
    for (auto local : states) for (auto monitor : states) {
        for (bool physical : {false, true}) for (bool notified : {false, true}) {
            for (bool ordinary : {false, true}) {
                const Observation observation{local, monitor, physical};
                CHECK(observation.desktop(notified, ordinary, !physical) == Desktop::Disconnected);
                const auto desktop = observation.desktop(notified, ordinary, physical);
                CHECK((desktop == Desktop::Disconnected) ==
                      (local == State::Disconnected || monitor == State::Disconnected));
                CHECK((desktop == Desktop::Normal) ==
                      (local == State::Unlocked && (monitor == State::Absent ||
                       monitor == State::Unlocked || monitor == State::Unknown)
                       && ordinary && !notified));
                CHECK((desktop == Desktop::Locked) ==
                      (local == State::Locked && (monitor == State::Absent || monitor == State::Locked)
                       && physical));
            }
        }
    }
    const Observation unlocked{State::Unlocked, State::Absent, true};
    CHECK(unlocked.desktop(false, false, true) == Desktop::Protected);
    CHECK(unlocked.desktop(true, true, true) == Desktop::Unverified);
    const Observation lagging{State::Unlocked, State::Locked, true};
    CHECK(lagging.desktop(false, true, true) == Desktop::Unverified);
    return 0;
}
