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
    CHECK(!flow.feedbackLate(5000)); // static picture, audio can continue
    CHECK(flow.push(5000, 1000, false));
    CHECK(!flow.feedbackLate(5499) && flow.feedbackLate(5500));
    CHECK(flow.ack(5600) && !flow.feedbackLate(6600));
    CHECK(flow.push(7000, 1000, false) && flow.push(7001, 1000, false));
    CHECK(!flow.feedbackLate(7899) && flow.feedbackLate(7900)); // high baseline RTT
    CHECK(flow.ack(7901) && !flow.feedbackLate(7902));
    CHECK(flow.feedbackLate(8801) && !flow.stalled(8801));
    CHECK(flow.ack(8801) && !flow.feedbackLate(12000));

    // Only one interactive response can cross the byte limit after a
    // large video picture, and only if the local queue has actually drained.
    for (bool adaptive : {false, true}) {
        flow.reset({1080, 30, 4000}, adaptive);
        CHECK(flow.push(0, 115000, false));
        CHECK(!flow.ready(230, 0));
        flow.noteInput(100);
        CHECK(!flow.ready(229, 0) && flow.ready(230, 0) && !flow.ready(230, 1));
        CHECK(!flow.ready(301, 0)); // old input
        flow.noteInput(320);
        CHECK(flow.ready(320, 0) && flow.push(320, 3000, false));
        flow.noteInput(321);
        CHECK(!flow.ready(321, 0));
        CHECK(flow.ack(330) && flow.ready(331, 0));
        flow.reset({1080, 30, 4000}, adaptive);
        flow.noteInput(90);
        CHECK(flow.push(100, 80000, false) && !flow.ready(260, 0));
        flow.noteInput(610);
        CHECK(!flow.ready(610, 0)); // no recent ACK
        flow.reset({1080, 30, 4000}, adaptive);
        CHECK(flow.push(0, 180000, false));
        flow.noteInput(360);
        CHECK(!flow.ready(360, 0)); // excessive burst
        for (bool jpeg : {false, true}) {
            flow.reset({1080, 30, 4000}, adaptive);
            CHECK(flow.push(0, 80000, jpeg, !jpeg));
            flow.noteInput(200);
            CHECK(!flow.ready(200, 0)); // refinement or still JPEG
        }
    }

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
