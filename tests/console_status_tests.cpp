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
    return 0;
}
