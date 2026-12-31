#include "check.h"
#include <sr/viewer_role.h>
#include <iostream>

using sr::viewer::Viewer;
using sr::wire::DisplaySize;
using sr::wire::Input;
using sr::wire::Type;
using Action = Viewer::Action;

namespace {
constexpr Viewer::Options all{true, true, true, false, true};
constexpr DisplaySize hd{1280, 720}, full{1920, 1080};
constexpr std::uint8_t text[]{0x4f, 0x60, 0xd8, 0x3d, 0xde, 0};
constexpr std::uint8_t invalidText[]{0xd8, 0};
constexpr Input click{Input::Down, 1, 65535, 0};

void waiting(Viewer &v, Viewer::Options options)
{
    v.begin(10, false);
    CHECK(v.connected(20, options));
    CHECK(!v.displayNegotiated() && !v.canSwitchDisplay() && !v.textNegotiated());
    CHECK(!v.input(click, false) && !v.canSendText(text, false) && !v.canRelease());
    CHECK(!v.requestDesktopMode(hd) && !v.requestDisplay(hd));
}

Action grant(Viewer &v, std::uint8_t flags)
{
    return v.receive({Type::Grant, {&flags, 1}}, 30).action;
}

void permissions()
{
    Viewer v;
    waiting(v, all);
    CHECK(v.receive({Type::Deny, {}}, 30).action == Action::Deny);
    CHECK(v.phase() == Viewer::Phase::Idle);
    waiting(v, {.requireControl = true});
    CHECK(grant(v, 2) == Action::Invalid);
    waiting(v, all);
    CHECK(grant(v, 0) == Action::Grant);
    CHECK(!v.canSwitchDisplay() && !v.requestDesktopMode(hd));
    CHECK(!v.textNegotiated() && !v.canSendText(text, false));
    CHECK(!v.input(click, false) && !v.canRelease());
    CHECK(v.displayNegotiated() && v.requestDisplay(hd) == sr::wire::encodeDisplayLimit(hd));
    CHECK(!v.requestDisplay(hd) && !v.requestDisplay({63, 100}));
    CHECK(v.requestDisplay({}) == sr::wire::encodeDisplayLimit({}));
    waiting(v, {.desktopMode = true});
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(!v.canSwitchDisplay() && !v.requestDesktopMode(hd));
    CHECK(!v.canSendText(text, false));
    waiting(v, {.displayLimit = true});
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.requestDisplay(hd) && !v.requestDesktopMode(hd));
    waiting(v, all);
    CHECK(grant(v, 3) == Action::Grant);
    CHECK(v.canRelease() && !v.input(click, true));
    CHECK(v.input(click, false) == sr::wire::encodeInput(click));
    CHECK(!v.input({Input::Down, 4}, false));
    CHECK(v.canSendText(text, false) && !v.canSendText(text, true));
    CHECK(!v.canSendText(invalidText, false));
    CHECK(v.receive({Type::InputBlocked, {}}, 31).action == Action::InputBlocked);
    CHECK(v.tick(10031) == Viewer::Timer::Unresponsive);
    CHECK(!v.canRelease() && !v.textNegotiated() && !v.canSwitchDisplay());
    CHECK(!v.requestDisplay(full) && !v.input(click, false));
}

void desktop()
{
    Viewer v;
    waiting(v, all);
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(!v.requestDesktopMode({1, 1}));
    CHECK(v.requestDesktopMode(hd) == sr::wire::encodeDisplayLimit(hd));
    CHECK(v.requestDesktopMode(full) == sr::wire::encodeDisplayLimit(full));
    constexpr std::uint8_t stale[]{5, 0, 2, 208, 7, 128, 4, 56, 0};
    const auto late = v.receive({Type::DesktopResult, stale}, 40);
    CHECK(late.action == Action::DesktopResult && !late.current && !late.success);
    CHECK(late.requested == hd && late.actual == full && !v.requestDesktopMode(full));
    constexpr std::uint8_t mismatch[]{7, 128, 4, 56, 5, 0, 2, 208, 1};
    const auto failed = v.receive({Type::DesktopResult, mismatch}, 41);
    CHECK(failed.current && !failed.success && failed.actual == hd);
    CHECK(v.requestDesktopMode(full));
    constexpr std::uint8_t exact[]{7, 128, 4, 56, 7, 128, 4, 56, 1};
    const auto ok = v.receive({Type::DesktopResult, exact}, 42);
    CHECK(ok.current && ok.success && !v.requestDesktopMode(full));
    CHECK(v.requestDesktopMode({}));
    constexpr std::uint8_t restore[]{0, 0, 0, 0, 5, 0, 2, 208, 1};
    const auto reset = v.receive({Type::DesktopResult, restore}, 43);
    CHECK(reset.current && reset.success && reset.actual == hd);
    CHECK(v.requestDisplay(full) && v.requestDesktopMode(hd));
    v.stop();
    waiting(v, all);
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.requestDisplay(full) && v.requestDesktopMode(hd));
    for (int i : {1, 5, 8}) {
        waiting(v, all);
        CHECK(grant(v, 3) == Action::Grant);
        std::array<std::uint8_t, 9> malformed{};
        malformed[i] = 2;
        CHECK(v.receive({Type::DesktopResult, malformed}, 40).action == Action::Invalid);
        CHECK(!v.control() && !v.audio() && v.phase() == Viewer::Phase::Idle);
    }
    waiting(v, {.displayLimit = true});
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.receive({Type::DesktopResult, exact}, 40).action == Action::Invalid);
}

void desktopLock()
{
    Viewer v;
    constexpr std::uint8_t locked[]{1}, unlocked[]{0}, invalid[]{2}, extra[]{0, 1};
    auto options = all;
    options.desktopLock = true;
    waiting(v, options);
    CHECK(v.receive({Type::DesktopLock, locked}, 25).action == Action::Invalid);
    waiting(v, all); // legacy negotiation
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.receive({Type::DesktopLock, locked}, 31).action == Action::Invalid);
    for (const auto bad : {sr::wire::Bytes{}, sr::wire::Bytes(invalid), sr::wire::Bytes(extra)}) {
        waiting(v, options);
        CHECK(grant(v, 1) == Action::Grant);
        CHECK(v.receive({Type::DesktopLock, bad}, 31).action == Action::Invalid);
        CHECK(!v.control() && !v.desktopLocked() && v.phase() == Viewer::Phase::Idle);
    }

    for (int flags : {0, 3}) {
        waiting(v, options);
        CHECK(grant(v, flags) == Action::Grant);
        const bool granted = flags != 0;
        CHECK(v.requestDesktopMode(hd).has_value() == granted);
        CHECK(v.receive({Type::DesktopLock, locked}, 31).action == Action::DesktopLock);
        CHECK(v.receive({Type::DesktopLock, locked}, 32).action == Action::DesktopLock);
        CHECK(v.desktopLocked() && v.control() == granted && v.audio() == granted);
        CHECK(!v.canSendInput(false) && !v.input(click, false) && !v.canSendText(text, false));
        CHECK(!v.canSwitchDisplay() && !v.requestDesktopMode(full));
        CHECK(v.canRelease() == granted && v.requestDisplay(hd));
        CHECK(v.tick(33) == Viewer::Timer::Ping);
        CHECK(v.receive({Type::Pong, {}}, 34).action == Action::Pong);
        constexpr std::uint8_t frame[]{1, 2, 3};
        CHECK(v.receive({Type::Frame, frame}, 35).action == Action::Frame);
        CHECK(v.decoded(v.latestFrame(), 36));
        CHECK(v.receive({Type::DesktopLock, unlocked}, 37).action == Action::DesktopLock);
        CHECK(!v.desktopLocked() && v.control() == granted && v.audio() == granted);
        CHECK(v.input(click, false).has_value() == granted && !v.input(click, true));
        CHECK(v.canSendText(text, false) == granted && !v.canSendText(text, true));
        CHECK(v.requestDesktopMode(hd).has_value() == granted);
    }
    CHECK(v.receive({Type::DesktopLock, locked}, 38).action == Action::DesktopLock);
    CHECK(v.tick(10035) == Viewer::Timer::Unresponsive && !v.desktopLocked());
    waiting(v, options);
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.receive({Type::DesktopLock, locked}, 39).action == Action::DesktopLock);
    waiting(v, {});
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(!v.desktopLocked() && v.input(click, false));
}

void cursorShape()
{
    Viewer v;
    constexpr Viewer::Options mobile{.desktopLock = true, .cursorShape = true};
    constexpr std::uint8_t textCursor[]{1}, arrow[]{0}, invalid[]{11}, extra[]{0, 1};
    waiting(v, mobile);
    CHECK(v.receive({Type::CursorShape, textCursor}, 25).action == Action::Invalid);
    waiting(v, all);
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.receive({Type::CursorShape, textCursor}, 31).action == Action::Invalid);
    waiting(v, mobile);
    CHECK(grant(v, 0) == Action::Grant);
    CHECK(v.receive({Type::CursorShape, textCursor}, 31).action == Action::Invalid);
    for (const auto bad : {sr::wire::Bytes{}, sr::wire::Bytes(invalid), sr::wire::Bytes(extra)}) {
        waiting(v, mobile);
        CHECK(grant(v, 1) == Action::Grant);
        CHECK(v.receive({Type::CursorShape, bad}, 31).action == Action::Invalid);
    }
    waiting(v, mobile);
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.receive({Type::CursorShape, textCursor}, 31).action == Action::CursorShape);
    CHECK(v.receive({Type::CursorShape, arrow}, 32).action == Action::CursorShape);
    CHECK(v.input(click, false) && !v.oldestFrame());
    constexpr std::uint8_t locked[]{1};
    CHECK(v.receive({Type::DesktopLock, locked}, 33).action == Action::DesktopLock);
    CHECK(v.receive({Type::CursorShape, textCursor}, 34).action == Action::Invalid);
}

void hevcFrames()
{
    Viewer v;
    constexpr std::uint8_t hevc[]{'H', 'E', 'V', 'C', 0, 0, 1, 0x40, 1};
    constexpr std::uint8_t avc[]{0, 0, 1, 0x67}, jpeg[]{0xff, 0xd8};
    waiting(v, all);
    CHECK(grant(v, 3) == Action::Grant);
    CHECK(v.receive({Type::Frame, hevc}, 31).action == Action::Invalid);
    waiting(v, {.hevc = true});
    CHECK(grant(v, 0) == Action::Grant);
    CHECK(v.receive({Type::Frame, sr::wire::HevcPrefix}, 31).action == Action::Invalid);
    waiting(v, {.hevc = true});
    CHECK(grant(v, 0) == Action::Grant);
    const auto first = v.receive({Type::Frame, hevc}, 32);
    CHECK(first.action == Action::Frame && first.hevc);
    const auto second = v.receive({Type::Frame, avc}, 33);
    CHECK(second.action == Action::Frame && !second.hevc);
    const auto third = v.receive({Type::Frame, jpeg}, 34);
    CHECK(third.action == Action::Frame && !third.hevc);
    CHECK(!v.decoded(v.latestFrame(), 35));
    for (int i = 0; i < 3; ++i) CHECK(v.decoded(v.oldestFrame(), 36 + i));
    CHECK(v.receive({Type::VideoFallback, {}}, 39).action == Action::Invalid);
}

void channels()
{
    Viewer v;
    constexpr std::uint8_t frame[]{1};
    constexpr std::uint8_t file[]{7, 1, 0, 0, 0, 0, 0, 0, 0};
    constexpr std::uint8_t version[]{1, '0', '.', '1', '.', '2'};
    std::array<std::uint8_t, sr::wire::AudioBytes> audio{};
    waiting(v, all);
    CHECK(grant(v, 3) == Action::Grant);
    CHECK(v.tick(40) == Viewer::Timer::Ping);
    CHECK(v.receive({Type::Pong, {}}, 50).action == Action::Pong && v.latency() == 10);
    CHECK(v.receive({Type::HostVersion, version}, 51).action == Action::PeerUpdate);
    CHECK(v.receive({Type::Audio, audio}, 52).action == Action::Audio);
    CHECK(v.receive({Type::AudioStopped, {}}, 53).action == Action::AudioStopped);
    CHECK(!v.audio() && v.control());
    CHECK(v.receive({Type::Frame, frame}, 54).action == Action::Frame);
    const auto ticket = v.latestFrame();
    CHECK(ticket && v.oldestFrame() == ticket);
    CHECK(v.receive({Type::Audio, audio}, 55).action == Action::Invalid);
    waiting(v, all);
    CHECK(grant(v, 0) == Action::Grant);
    CHECK(v.receive({Type::File, file}, 60).action == Action::File);
    CHECK(v.receive({Type::Frame, frame}, 61).action == Action::Frame);
    CHECK(!v.decoded(ticket, 62) && v.decoded(v.latestFrame(), 63));
    CHECK(v.receive({Type::HostVersion, version}, 64).action == Action::Invalid);
    waiting(v, {});
    CHECK(grant(v, 1) == Action::Grant);
    CHECK(v.receive({Type::HostVersion, version}, 65).action == Action::Invalid);
}
}

int main()
try {
    permissions();
    desktop();
    desktopLock();
    cursorShape();
    hevcFrames();
    channels();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
