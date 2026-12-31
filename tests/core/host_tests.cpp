#include <sr/host.h>
#include "check.h"
#include <iostream>

using sr::host::Host;
using sr::wire::Type;
using Phase = Host::Phase;
using Action = Host::Action;
using Timer = Host::Timer;

namespace {
constexpr Host::Options full{true, true, true, true};
constexpr std::uint8_t frame[]{0, 0, 1};
constexpr std::uint8_t version[]{'0', '.', '1', '.', '2'};
constexpr std::uint8_t text[]{0x4f, 0x60, 0xd8, 0x3d, 0xde, 0};
constexpr std::uint8_t size[]{5, 0, 2, 0xd0};
const sr::wire::Input button{sr::wire::Input::Down, 1, 321, 456};
const auto input = sr::wire::encodeInput(button);

void sharing(Host &h, sr::wire::Grant grant = {true, true}, Host::Options options = full)
{
    h.begin(10, options);
    CHECK(h.phase() == Phase::Authorizing && !h.control() && !h.audio());
    CHECK(h.stream().pendingCount() == 0 && !h.canSendFrame(11, 0, false));
    CHECK(!h.displayNegotiated() && !h.canSwitchDisplay());
    CHECK(h.grant(20, grant) && h.phase() == Phase::Sharing);
    CHECK(h.displayNegotiated() == options.displayLimit);
    CHECK(h.canSwitchDisplay() == (options.displayLimit && options.desktopMode && grant.control));
    CHECK(h.control() == grant.control && h.audio() == grant.audio);
}

void invalid(Host &h, Type type, sr::wire::Bytes payload = {})
{
    CHECK(h.receive({type, payload}, 25, {}).action == Action::Invalid);
    CHECK(h.phase() == Phase::Idle && !h.control() && !h.audio());
    CHECK(!h.canSendFrame(26, 0, false) && !h.stream().pendingCount());
}

void permissions()
{
    Host h;
    CHECK(!h.grant(0, {true, true}) && !h.stopAudio() && !h.encoded(0, frame));
    h.begin(10, full);
    invalid(h, Type::Input, input);
    CHECK(!h.grant(30, {true, true}));
    h.begin(10, full);
    invalid(h, Type::Ping);
    for (int flags = 0; flags < 4; ++flags) {
        sharing(h, {bool(flags & 1), bool(flags & 2)});
        CHECK(!h.grant(21, {true, true}));
        CHECK(h.control() == bool(flags & 1) && h.audio() == bool(flags & 2));
        std::uint8_t audio[sr::wire::AudioBytes]{};
        CHECK(h.allowAudio(audio) == bool(flags & 2));
        audio[2] = 89;
        CHECK(!h.allowAudio(audio));
        CHECK(h.stopAudio() == bool(flags & 2));
        audio[2] = 0;
        CHECK(!h.audio() && !h.allowAudio(audio) && !h.stopAudio());
        CHECK(h.control() == bool(flags & 1));
        h.stop();
        h.stop();
        CHECK(!h.control() && !h.audio() && !h.warnInputBlocked(40));
    }

    // File requests are handled by a separate local approval transaction.
    sharing(h, {false, true});
    constexpr std::uint8_t file[9]{};
    CHECK(h.receive({Type::File, file}, 22, {}).action == Action::File);
    CHECK(h.receive({Type::DisplayLimit, size}, 23, {}).action == Action::DisplayLimit);
    CHECK(!h.warnInputBlocked(24));
    invalid(h, Type::DesktopMode, size);
    sharing(h, {});
    invalid(h, Type::Release);
    sharing(h, {});
    invalid(h, Type::Input, input);
    sharing(h, {});
    invalid(h, Type::Text, text);
    sharing(h, {});
    invalid(h, Type::RequestUpdate, version);
    sharing(h);
    invalid(h, Type::File, frame);
}

void inputGuards()
{
    Host h;
    sharing(h);
    const auto event = h.receive({Type::Input, input}, 21, {});
    CHECK(event.action == Action::Input && event.input == button);
    CHECK(h.receive({Type::Text, text}, 22, {}).action == Action::Text);
    CHECK(h.receive({Type::Input, input}, 23, {false, true, false}).action == Action::FilePanelInput);
    for (auto guards : {Host::Guards{true}, Host::Guards{false, false, true},
                        Host::Guards{false, true, true}, Host::Guards{true, true, false}}) {
        CHECK(h.receive({Type::Input, input}, 24, guards).action == Action::Ignore);
        CHECK(h.receive({Type::Text, text}, 24, guards).action == Action::InputBlocked);
        CHECK(h.receive({Type::Release, {}}, 24, guards).action == Action::Release);
    }
    CHECK(h.receive({Type::Text, text}, 24, {false, true}).action == Action::InputBlocked);
    CHECK(h.warnInputBlocked(24) && !h.warnInputBlocked(3024) && h.warnInputBlocked(3025));
    constexpr std::uint8_t malformed[]{0, 10};
    CHECK(h.receive({Type::Text, malformed}, 3026, {true}).action == Action::Invalid);
    CHECK(h.phase() == Phase::Idle);
    sharing(h);
    auto bad = input;
    bad[1] = 0;
    invalid(h, Type::Input, bad);
    sharing(h, {true, false}, {});
    invalid(h, Type::Text, text);
}

void extensions()
{
    Host h;
    sharing(h);
    const auto limit = h.receive({Type::DisplayLimit, size}, 21, {});
    CHECK(limit.action == Action::DisplayLimit && limit.size.width == 1280 && limit.size.height == 720);
    const auto mode = h.receive({Type::DesktopMode, size}, 22, {});
    CHECK(mode.action == Action::DesktopMode && mode.size == limit.size);
    constexpr std::uint8_t reset[4]{};
    CHECK(h.receive({Type::DesktopMode, reset}, 23, {}).size == sr::wire::DisplaySize{});
    constexpr std::uint8_t invalidSize[]{0, 0, 0, 32};
    invalid(h, Type::DesktopMode, invalidSize);
    sharing(h, {true, false}, {true});
    invalid(h, Type::DesktopMode, size);
    sharing(h, {true, false}, {false, true});
    invalid(h, Type::DesktopMode, size);
    sharing(h, {true, false}, {});
    invalid(h, Type::DisplayLimit, size);

    sharing(h);
    CHECK(h.receive({Type::RequestUpdate, version}, 21, {}).action == Action::PeerUpdate);
    CHECK(h.receive({Type::RestartAck, {}}, 22, {true}).action == Action::PeerUpdate);
    invalid(h, Type::RestartAck, frame);
    sharing(h, {true, false}, {});
    invalid(h, Type::RequestUpdate, version);
    sharing(h);
    constexpr std::uint8_t status[2]{};
    invalid(h, Type::UpdateStatus, status);
    sharing(h);
    invalid(h, Type::Frame, frame);
    sharing(h);
    invalid(h, Type::Pong);
    sharing(h);
    constexpr std::uint8_t locked[]{1};
    invalid(h, Type::DesktopLock, locked); // status is host-to-viewer only
    sharing(h);
    invalid(h, Type::CursorShape, locked);
}

void hevcFallback()
{
    Host h;
    constexpr std::uint8_t hevc[]{'H', 'E', 'V', 'C', 0, 0, 1, 0x40, 1};
    sharing(h);
    CHECK(!h.hevcNegotiated() && !h.encoded(21, hevc));
    sharing(h);
    invalid(h, Type::VideoFallback);
    sharing(h, {}, {.hevc = true});
    CHECK(!h.encoded(21, sr::wire::HevcPrefix));
    sharing(h, {}, {.hevc = true});
    invalid(h, Type::VideoFallback, frame);
    sharing(h, {}, {.hevc = true});
    CHECK(h.hevcNegotiated() && h.encoded(21, hevc) && h.encoded(22, hevc));
    CHECK(h.receive({Type::VideoFallback, {}}, 23, {}).action == Action::VideoFallback);
    CHECK(!h.hevcNegotiated() && h.stream().pendingCount() == 2);
    CHECK(h.encoded(24, frame));
    for (int i = 0; i < 3; ++i)
        CHECK(h.receive({Type::FrameAck, {}}, 25 + i, {}).action == Action::FrameAcknowledged);
    CHECK(h.stream().pendingCount() == 0 && h.phase() == Phase::Sharing);
    CHECK(!h.encoded(28, hevc));
    sharing(h, {}, {.hevc = true});
    CHECK(h.hevcNegotiated());
}

void timers()
{
    Host h;
    h.begin(10, {});
    CHECK(h.tick(30009) == Timer::None && h.tick(30010) == Timer::ConsentTimeout);
    CHECK(h.phase() == Phase::Idle && !h.grant(30011, {true, true}));
    h.begin(10, {});
    CHECK(!h.grant(30010, {true, true}) && h.phase() == Phase::Idle);
    h.begin(10, {});
    CHECK(h.grant(30009, {false, false}));
    CHECK(h.tick(40009) == Timer::None && h.tick(40010) == Timer::Unresponsive);
    sharing(h);
    CHECK(h.receive({Type::Ping, {}}, 2000, {}).action == Action::Pong);
    CHECK(h.tick(12000) == Timer::None && h.tick(12001) == Timer::Unresponsive);
    CHECK(!h.control() && !h.audio() && h.tick(12002) == Timer::None);
    sharing(h);
    CHECK(h.encoded(100, frame));
    CHECK(h.receive({Type::Ping, {}}, 9500, {}).action == Action::Pong);
    CHECK(h.tick(10100) == Timer::None && h.tick(10101) == Timer::Unresponsive);
    CHECK(h.stream().pendingCount() == 0 && !h.audio());
}

void video()
{
    Host h;
    const sr::session::VideoSettings profile{720, 30, 1000, false, true};
    CHECK(h.configure(profile, false));
    sharing(h, {});
    CHECK(!h.configure({}, true) && h.stream().target() == profile);
    CHECK(!h.canSendFrame(22, 0, true) && !h.canSendFrame(22, 100000, false));
    CHECK(h.canSendFrame(22, 0, false));
    std::uint8_t jpeg[1000]{0xff, 0xd8};
    CHECK(h.encoded(22, jpeg) && !h.canSendFrame(23, 0, false));
    CHECK(h.receive({Type::FrameAck, {}}, 26, {}).action == Action::FrameAcknowledged);
    CHECK(h.stream().delay() == 4 && h.canSendFrame(30, 0, false));
    CHECK(h.receive({Type::FrameAck, {}}, 31, {}).action == Action::Invalid);
    CHECK(h.phase() == Phase::Idle && !h.stream().adaptive() && h.stream().target() == profile);
    sharing(h);
    CHECK(h.stream().delay() == -1);
    for (int i = 0; i < sr::session::StreamControl::MaxFrames; ++i)
        CHECK(h.encoded(40 + i, frame));
    CHECK(!h.canSendFrame(80, 0, false) && !h.encoded(80, frame));
    CHECK(h.phase() == Phase::Idle && !h.stream().pendingCount());
    sharing(h);
    CHECK(!h.encoded(21, {}) && h.phase() == Phase::Idle);
    CHECK(h.configure({}, true));
    sharing(h);
    h.sample(1020, 1000000, 1000);
    h.sample(2020, 1000000, 1000);
    CHECK(h.stream().level() == 1);
    h.stop();
    CHECK(!h.stream().level());
}
}

int main()
try {
    permissions();
    inputGuards();
    extensions();
    hevcFallback();
    timers();
    video();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
