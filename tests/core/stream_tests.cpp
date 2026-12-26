#include <sr/stream_control.h>
#include <sr/wire.h>
#include "check.h"
#include <iostream>

using namespace sr::session;

int main()
try {
    CHECK(!VideoSettings::fromOptions(900, 60, 12, 0));
    CHECK(!VideoSettings::fromOptions(1080, 14, 12, 0));
    CHECK(!VideoSettings::fromOptions(1080, 60, 101, 0));
    CHECK(!VideoSettings::fromOptions(1080, 60, 12, 3));
    const auto target = VideoSettings::fromOptions(1440, 240, 10, 1);
    CHECK(target && !target->hardware && !target->jpegOnly && target->bitrateKbps == 10000);
    StreamControl flow;
    flow.reset(*target, true);
    CHECK(!flow.ack(0) && flow.window() == 2 && flow.ready(0, 0));
    CHECK(!flow.push(0, 0, false) && !flow.push(0, sr::wire::MaxFrame + 1, false));
    CHECK(flow.push(0, 1000, false) && flow.ack(150));
    CHECK(flow.delay() == 150 && flow.window() == StreamControl::MaxFrames);
    for (int i = 0; i < StreamControl::MaxFrames; ++i)
        CHECK(flow.push(200 + i, 1000, false));
    CHECK(!flow.ready(220, 0) && !flow.push(220, 100, false));
    CHECK(!flow.stalled(10200) && flow.stalled(10201));
    CHECK(flow.ack(10201) && !flow.stalled(10201)); // oldest first
    flow.reset({1080, 60, 8000, false, true}, false);
    CHECK(flow.pendingCount() == 0 && !flow.ack(0));
    CHECK(flow.push(100, 100000, true) && flow.ack(101));
    CHECK(!flow.ready(199, 0) && flow.ready(200, 0));
    CHECK(!flow.ready(200, 40000) && flow.audioQueueLimit() > 40000);

    flow.reset(*target, true);
    for (int i = 1; i <= 30; ++i) flow.sample(1000 * i, 256 * 1024);
    CHECK(flow.level() == 6 && flow.current().bitrateKbps == 400 && flow.current().height == 360);
    for (int i = 31; i <= 40; ++i) flow.sample(1000 * i, 0);
    CHECK(flow.level() == 6); // a still screen is not evidence of recovery
    for (int i = 41; i <= 76; ++i) {
        const auto now = 1000 * i;
        CHECK(flow.push(now - 10, 1000, false));
        CHECK(flow.ack(now));
        flow.sample(now, 0);
    }
    CHECK(flow.current() == *target && flow.level() == 0);
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
