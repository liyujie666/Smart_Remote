// Deterministic 1 ms virtual clock. No sockets, codec, loss, congestion
// control in the transport, or GUI. Link capacities are payload kilobits/s.
// Compile with the same StreamControl header and implementation being tested.
#include <sr/stream_control.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
struct Stage {
    const char *name;
    int seconds, kbps;
    int delay = 115, jitter = 15, sourceFps = 60;
    int alternateKbps = 0;
    int ackBatchMs = 0;
};

struct Changes {
    int cuts = 0, raises = 0;
    void observe(int oldValue, int newValue)
    {
        cuts += newValue < oldValue;
        raises += newValue > oldValue;
    }
};

struct Picture {
    int sent, remainingBits, bytes, ack = 0;
};

struct Sustained {
    int since = -1, result = -1;
    void observe(int elapsed, bool match)
    {
        if (result >= 0) return;
        if (!match) since = -1;
        else if (since < 0) since = elapsed;
        else if (elapsed - since >= 5000) result = since;
    }
};

// Older baseline headers predate the capacity estimator. They can report
// full settings, but not whether the controller has accepted the probe.
template<typename Flow>
bool confirmed(const Flow &flow)
{
    if constexpr (requires { flow.estimatedKbps(); }) return flow.estimatedKbps() == 0;
    return false;
}

// Preserve the wire queue, ACK order, capture schedule and rate controller
// across all stages. A change in link speed also applies to frames in flight.
class Replay {
    const char *scenario;
    const int target;
    const bool visible, extended, burst;
    sr::session::StreamControl flow;
    std::deque<Picture> wire, acks;
    int now = 0, queuedBits = 0, lastReceived = 0, phase = 0;
    double next = 0;
    bool disconnected = false;

public:
    Replay(const char *name, int kbps, bool visibleQueue = false, bool recovery = false, bool uneven = false)
        : scenario(name), target(kbps), visible(visibleQueue), extended(recovery), burst(uneven)
    {
        flow.reset({1080, 60, target}, true);
    }

    void run(Stage s, bool restore = false)
    {
        const int start = now;
        const int duration = s.seconds * 1000;
        int maxGap = 0, lastArrival = extended ? lastReceived : start, minHeight = flow.current().height;
        const int initial = flow.current().bitrateKbps;
        const int goal = std::min(s.kbps, target);
        int raised = -1, over = 0, peak = initial;
        long long firstBytes = 0, tailBytes = 0;
        Sustained recovery, verified, band;
        // A partial recovery need only sustain 80-100% of the attainable
        // target. An unchanged weak link can start inside this band at t=0.
        const auto inBand = [goal](int rate) { return rate * 5 >= goal * 4 && rate <= goal; };
        if (extended) band.observe(0, inBand(initial));
        Changes rate, level;
        std::vector<int> delays, tailRates;
        while (!disconnected && now - start < duration) {
            ++now;
            const int elapsed = now - start;
            const bool high = s.alternateKbps && ((elapsed - 1) / 5000) % 2;
            int available = high ? s.alternateKbps : s.kbps; // bits per ms
            while (available > 0 && !wire.empty()) {
                auto &p = wire.front();
                const int used = std::min(available, p.remainingBits);
                available -= used;
                queuedBits -= used;
                p.remainingBits -= used;
                if (p.remainingBits) break;
                maxGap = std::max(maxGap, now - lastArrival);
                lastArrival = lastReceived = now;
                if (elapsed <= 10000) firstBytes += p.bytes;
                if (elapsed > duration - 20000) tailBytes += p.bytes;
                const int jitter = s.jitter * std::abs(500 - p.sent % 1000) / 500;
                p.ack = std::max(now + s.delay + jitter, acks.empty() ? 0 : acks.back().ack);
                // Hold individual ACKs until the next batch boundary without
                // combining them or changing the forward link or FIFO order.
                if (s.ackBatchMs)
                    p.ack = (p.ack + s.ackBatchMs - 1) / s.ackBatchMs * s.ackBatchMs;
                acks.push_back(p);
                wire.pop_front();
            }
            while (!acks.empty() && acks.front().ack <= now) {
                delays.push_back(now - acks.front().sent);
                if (!flow.ack(now)) throw std::runtime_error("unmatched ACK");
                acks.pop_front();
            }
            // Only the stream's oldest-picture timeout is modeled. A link
            // outage terminating the session leaves later stages unobserved.
            if (flow.stalled(now)) {
                disconnected = true;
                break;
            }
            // Hidden queue models an empty local socket ahead of a remote
            // bottleneck. The visible variant exposes the entire wire backlog.
            const int queued = visible ? (queuedBits + 7) / 8 : 0;
            if (now % 1000 == 0) {
                const int oldRate = flow.current().bitrateKbps, oldLevel = flow.level();
                flow.sample(now, queued, 1000);
                const auto current = flow.current();
                rate.observe(oldRate, current.bitrateKbps);
                level.observe(-oldLevel, -flow.level()); // a larger index means a quality cut
                minHeight = std::min(minHeight, current.height);
                if (elapsed > duration - 20000) tailRates.push_back(current.bitrateKbps);
                // Recovery is the first return to the full requested profile
                // sustained for five seconds. -1 means not observed/applicable.
                const bool full = flow.level() == 0 && current.bitrateKbps == target;
                if (restore) recovery.observe(elapsed, full);
                if (extended) {
                    if (restore) verified.observe(elapsed, full && confirmed(flow));
                    band.observe(elapsed, inBand(current.bitrateKbps));
                    if (raised < 0 && current.bitrateKbps > oldRate) raised = elapsed;
                    // The old setting governed the just-completed second.
                    if (oldRate > s.kbps) over += 1000;
                    peak = std::max(peak, current.bitrateKbps);
                }
            }
            if (now < next || !flow.ready(now, queued)) continue;
            const auto settings = flow.current();
            next = std::max(next, now - 0.99) + 1000.0 / std::min(s.sourceFps, settings.fps);
            // Match the existing equal-frame model, including sparse sources.
            int bytes = settings.bitrateKbps * 1000 / (8 * settings.fps);
            if (burst) {
                // 4x, six half frames, three normal frames. Exactly ten
                // frames' budget at a fixed setting, even for odd sizes.
                if (!phase) bytes *= 4;
                else if (phase <= 6) bytes = (bytes + phase % 2) / 2;
                phase = (phase + 1) % 10;
            }
            if (!flow.push(now, bytes, false)) throw std::runtime_error("rejected admitted frame");
            wire.push_back({now, 8 * bytes, bytes});
            queuedBits += 8 * bytes;
        }
        const int observed = now - start;
        // Include partial gaps at the stage edges so a silent tail cannot win.
        maxGap = std::max(maxGap, now - lastArrival);
        std::sort(delays.begin(), delays.end());
        std::sort(tailRates.begin(), tailRates.end());
        const int p95 = delays.empty() ? -1 : delays[(95 * delays.size() - 1) / 100];
        const int median = tailRates.empty() ? -1 : tailRates[tailRates.size() / 2];
        std::printf("%s,%d,%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.3f,%d,%d,%d,%d",
                    scenario, target, s.name, s.kbps, s.alternateKbps, s.seconds, observed,
                    median, observed ? flow.current().bitrateKbps : -1, observed ? minHeight : -1,
                    rate.cuts, rate.raises, level.cuts, level.raises, int(delays.size()),
                    observed ? 1000.0 * delays.size() / observed : 0.0,
                    p95, maxGap, recovery.result, int(disconnected));
        if (extended) {
            // Count complete forward arrivals, independent of ACK timing.
            const int tail = observed - std::max(0, duration - 20000);
            std::printf(",%d,%d,%d,%d,%d,%d,%.1f,%.1f", initial, raised, band.result,
                        verified.result, over, peak, observed ? 8.0 * firstBytes / std::min(10000, observed) : -1.,
                        tail > 0 ? 8.0 * tailBytes / tail : -1.);
        }
        std::putchar('\n');
    }
};

void recoveryCases(const char *name, int delay, int jitter, bool burst)
{
    const auto stage = [=](const char *label, int kbps, int seconds = 120) {
        return Stage{label, seconds, kbps, delay, jitter};
    };
    // Copy entire prefixes, including in-flight pictures, frame phase and
    // adaptation history. Only the next link condition changes per branch.
    Replay warm(name, 12000, false, true, burst);
    warm.run(stage("warm", 30000, 10));
    auto four = warm;
    four.run(stage("limit4", 4000, 75));
    auto one = four;
    one.run(stage("limit1", 1000, 45));
    for (auto s : {stage("1_to_1", 1000), stage("1_to_1p5", 1500), stage("1_to_2", 2000),
                   stage("1_to_4", 4000), stage("1_to_30", 30000)}) {
        auto branch = one;
        branch.run(s, s.kbps == 30000);
    }
    for (auto s : {stage("4_to_4", 4000), stage("4_to_6", 6000), stage("4_to_8", 8000),
                   stage("4_to_30", 30000), Stage{"delay_only", 120, 4000, delay == 115 ? 40 : 3, jitter}}) {
        auto branch = four;
        branch.run(s, s.kbps == 30000);
    }
    warm.run(stage("quick_limit4", 4000, 6));
    warm.run(stage("quick_restore", 30000), true);
    four.run(stage("brief_fast", 30000, 4));
    four.run(stage("back4", 4000));
}
}

int main(int argc, char **argv)
{
    const bool recovery = argc == 2 && std::string_view(argv[1]) == "--recovery";
    if (argc != 1 && !recovery) return 1;
    std::printf("scenario,target_kbps,stage,link_kbps,alternate_kbps,seconds,observed_ms,"
              "tail20_median_kbps,end_kbps,min_height,rate_cuts,rate_raises,level_cuts,level_raises,"
              "acks,ack_fps,ack_p95_ms,max_receive_gap_ms,recovery_ms,disconnected");
    if (recovery) {
        std::puts(",start_kbps,first_raise_ms,band_ms,verified_ms,over_ms,peak_target_kbps,"
                  "first10_rx_kbps,tail20_rx_kbps");
        recoveryCases("flat_long", 115, 15, false);
        recoveryCases("flat_short", 10, 0, false);
        recoveryCases("burst_long", 115, 15, true);
        recoveryCases("burst_short", 10, 0, true);
        return 0;
    }
    std::putchar('\n');
    for (const int target : {12000, 24000, 100000}) {
        const int fast = std::max(30000, 2 * target);
        Replay run("step", target);
        run.run({"warm", 10, fast});
        run.run({"constrained", 75, 4000});
        run.run({"severe", 45, 1000});
        run.run({"restore", 120, fast}, true);
    }
    Replay visible("visible_queue", 12000, true);
    visible.run({"warm", 10, 30000});
    visible.run({"constrained", 75, 4000});
    visible.run({"severe", 45, 1000});
    visible.run({"restore", 120, 30000}, true);
    Replay varying("alternating", 12000);
    varying.run({"warm", 10, 30000});
    varying.run({"variation", 90, 3200, 115, 15, 60, 4800});
    varying.run({"restore", 120, 30000}, true);
    Replay("stable_delay", 12000).run({"control", 60, 25000, 220, 15});
    Replay("relay_jitter", 12000).run({"control", 60, 30000, 105, 110});
    Replay("sparse_3fps", 12000).run({"control", 60, 25000, 130, 100, 3});

    // Independent cold starts. Keep the original 22 rows above unchanged.
    Replay("cold_start", 12000).run({"500kbps", 60, 500});
    Replay("cold_start", 12000).run({"2000kbps", 60, 2000});
    Replay("cold_start", 12000).run({"8000kbps", 60, 8000});
    Replay("low_delay", 12000).run({"fixed", 60, 4000, 10, 0});
    Replay("ack_regular", 12000).run({"control", 60, 30000, 40, 0});
    Replay("ack_batch_80ms", 12000).run({"control", 60, 30000, 40, 0, 60, 0, 80});
}
