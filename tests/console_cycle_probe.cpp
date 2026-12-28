#include "console/console_status.h"
#include <cstdio>
#include <cstring>

namespace {
using sr::console::State;
constexpr ULONGLONG TimeoutMs = 120000;
constexpr DWORD IntervalMs = 250;
enum Result { Waiting = -1, Success = 0, SelfTestFailed = 1, BadArguments = 2, QueryFailed = 3,
              Disconnected = 4, StartLocked = 5, TimedOut = 6 };
enum class Phase { Start, AwaitLock, AwaitUnlock };

using sr::console::Observation;

bool interrupted(Observation previous, Observation current)
{
    return previous.instance != current.instance || previous.boundary != current.boundary;
}

Result observe(Phase &phase, Observation s, bool watch, ULONGLONG elapsed)
{
    if (!s.physical || s.wts == State::Disconnected || s.monitor == State::Disconnected)
        return Disconnected;
    if ((s.wts != State::Locked && s.wts != State::Unlocked) ||
        s.monitor == State::Unavailable)
        return QueryFailed;
    if (!watch) return Success;
    if (elapsed >= TimeoutMs) return TimedOut;
    // Measure WTS only. An authenticated LocalService snapshot can be
    // Unknown without invalidating a direct query of our own session.
    if (phase == Phase::Start) {
        if (s.wts != State::Unlocked) return StartLocked;
        phase = Phase::AwaitLock;
    } else if (phase == Phase::AwaitLock && s.wts == State::Locked) {
        phase = Phase::AwaitUnlock;
    } else if (phase == Phase::AwaitUnlock && s.wts == State::Unlocked &&
               s.monitor != State::Locked) {
        return Success;
    }
    return Waiting;
}

int selfTest()
{
    constexpr Observation unlocked{State::Unlocked, State::Absent, true};
    constexpr Observation locked{State::Locked, State::Absent, true};
    constexpr Observation tagged{State::Unlocked, State::Unlocked, true, 10, 1};
    if (interrupted(tagged, {State::Locked, State::Locked, true, 10, 1}) ||
        !interrupted(tagged, {State::Unlocked, State::Unlocked, true, 10, 3}) ||
        !interrupted(tagged, {State::Unlocked, State::Unlocked, true, 11, 1}) ||
        !interrupted(tagged, unlocked)) return SelfTestFailed;
    Phase phase = Phase::Start;
    if (observe(phase, locked, false, 0) != Success ||
        observe(phase, locked, true, 0) != StartLocked ||
        observe(phase, unlocked, true, 0) != Waiting ||
        observe(phase, unlocked, true, 250) != Waiting ||
        observe(phase, {State::Unlocked, State::Locked, true}, true, 500) != Waiting ||
        observe(phase, locked, true, 750) != Waiting ||
        observe(phase, locked, true, 1000) != Waiting ||
        observe(phase, {State::Unlocked, State::Locked, true}, true, 1100) != Waiting ||
        observe(phase, {State::Unknown, State::Unlocked, true}, true, 1250) != QueryFailed ||
        observe(phase, {State::Unlocked, State::Unavailable, true}, true, 1250) != QueryFailed ||
        observe(phase, {State::Disconnected, State::Absent, true}, true, 1250) != Disconnected ||
        observe(phase, {State::Unlocked, State::Disconnected, true}, true, 1250) != Disconnected ||
        observe(phase, {State::Unlocked, State::Absent, false}, true, 1250) != Disconnected ||
        observe(phase, {State::Unlocked, State::Unknown, true}, true, 1250) != Success ||
        observe(phase, unlocked, true, TimeoutMs) != TimedOut ||
        observe(phase, unlocked, true, 1250) != Success)
        return SelfTestFailed;
    return Success;
}

const char *name(State state)
{
    switch (state) {
    case State::Absent: return "absent";
    case State::Unavailable: return "unavailable";
    case State::Unknown: return "unknown";
    case State::Locked: return "locked";
    case State::Unlocked: return "unlocked";
    case State::Disconnected: return "disconnected";
    }
    return "unknown";
}
} // namespace

int main(int argc, char **argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--self-test")) return selfTest();
    const bool watch = argc == 2 && !std::strcmp(argv[1], "--watch");
    if (argc != 1 && !watch) {
        std::fprintf(stderr, "Usage: console_cycle_probe [--watch | --self-test]\n");
        return BadArguments;
    }
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        std::fprintf(stderr, "Cannot query the local process session.\n");
        return QueryFailed;
    }
    if (watch) {
        std::puts("Observing unlocked -> locked -> unlocked for up to 120 s. "
                  "Polling can miss transitions and cannot identify the unlock source.");
    }
    const auto start = GetTickCount64();
    Phase phase = Phase::Start;
    Observation previous{};
    Result result = Waiting;
    while (result == Waiting) {
        const auto current = sr::console::observeSession(session);
        const auto elapsed = GetTickCount64() - start;
        if (phase != Phase::Start && interrupted(previous, current)) {
            std::fprintf(stderr, "Monitor identity or console continuity changed.\n");
            return Disconnected;
        }
        if (phase == Phase::Start || current.wts != previous.wts || current.monitor != previous.monitor) {
            std::printf("%llu ms  wts=%s  monitor=%s  continuity=%s\n",
                        elapsed, name(current.wts), name(current.monitor),
                        current.instance && current.boundary ? "tracked" : "unavailable");
            std::fflush(stdout);
        }
        previous = current;
        result = observe(phase, current, watch, elapsed);
        if (result == Waiting) {
            const auto remaining = TimeoutMs - elapsed;
            Sleep(remaining < IntervalMs ? static_cast<DWORD>(remaining) : IntervalMs);
            if (GetTickCount64() - start >= TimeoutMs) result = TimedOut;
        }
    }
    switch (result) {
    case Success:
        if (watch) std::puts("Observed the WTS cycle on the original console session.");
        break;
    case QueryFailed: std::fprintf(stderr, "Cannot verify WTS or the console monitor.\n"); break;
    case Disconnected: std::fprintf(stderr, "Original physical console unavailable or changed.\n"); break;
    case StartLocked: std::fprintf(stderr, "Start --watch in an unlocked session.\n"); break;
    case TimedOut: std::fprintf(stderr, "Timed out before observing the full cycle.\n"); break;
    default: break;
    }
    return result;
}
