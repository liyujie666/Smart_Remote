#pragma once

#include <algorithm>
#include <cstdint>

namespace sr::lan::net {
// SRP1 loss recovery. Monotonic milliseconds, one instance per direction.
// Both the Qt tunnel and the SDK BIO still deliver every TLS byte in order.
struct Recovery {
    using Time = std::int64_t;
    struct Segment {
        Time first = 0, last = 0, gapSince = 0;
        int laterAcks = 0, timeouts = 0;
        bool early = false, full = false;
        bool retried() const { return early || timeouts != 0; }
    };

    int window() const { return probing ? 1 : limit; }

    void sent(Segment &s, Time now, int payload = 0)
    {
        s = {now, now};
        s.full = payload >= 1024;
    }

    // Only a newly retired selective ACK can count as evidence of a gap.
    // Old in-flight packets cannot prove a retransmission was lost.
    void later(Segment &gap, const Segment &acked, Time now)
    {
        if (gap.retried() && acked.first <= gap.last) return;
        if (!gap.laterAcks) gap.gapSince = now;
        gap.laterAcks = std::min(gap.laterAcks + 1, 3);
        fineUntil = now + 32;
    }

    void ack(const Segment &s, Time now)
    {
        lastAck = now;
        if (probing) {
            probing = false;
            // A sudden RTT increase can make every packet time out before
            // one unambiguous sample arrives. Allow one fresh flight.
            settleStart = now;
            settleTimeout = int(std::clamp<Time>(now - s.first + 100, 360, 1000));
        }
        if (!s.retried() && now - s.first < 1000) {
            // A duplicate can acknowledge either transmission, so only use
            // unambiguous samples for the RTT and its absolute deviation.
            const int sample = int(std::clamp<Time>(now - s.first, 1, 1000));
            if (settleStart >= 0 && s.first >= settleStart) {
                // Rebase on the first clean post-stall sample, never on an
                // ACK whose original and retry are indistinguishable.
                rtt = sample;
                variation = std::max(1, sample / 4);
                settleStart = -1;
            } else {
                const int delta = std::max(sample, rtt) - std::min(sample, rtt);
                variation = (3 * variation + delta + 2) / 4;
                rtt = (7 * rtt + sample + 4) / 8;
            }
            samples = std::min(samples + 1, 8);
            if (s.full) observeDelivery(now, sample);
            if (s.laterAcks) {
                // ACKs reordered on this path: allow the next hole more time.
                reorder = std::clamp(int(now - s.gapSince) + 2, reorder, 20);
                ordered = 0;
            } else if (++ordered == 128) {
                reorder = std::max(10, reorder - 1);
                ordered = 0;
            }
        }
        // Sparse losses on a high-bandwidth path can cut the window once
        // per RTT. Refill towards measured delivery capacity only while
        // feedback is fresh and the RTT shows no sustained queue growth.
        const bool refill = now < estimateUntil && limit < deliveryWindow &&
            rtt <= floorRtt + std::max(20, floorRtt / 4);
        if (limit < 192 && (limit < threshold || ++credits >= (refill ? 3 : limit))) {
            ++limit;
            credits = 0;
        }
    }

    // One short timer while confirming a gap. Idle connections and ordinary
    // in-order traffic keep the original 20 ms maintenance interval.
    int interval(Time now) const { return now < fineUntil ? 4 : 20; }
    void resumed(Time now) { resumedAt = now; }

    bool retry(Segment &s, Time now, bool oldest)
    {
        const Time age = now - s.last;
        const int timeout = std::clamp(rtt + std::max(55, 4 * variation), 120, 1000);
        const bool settling = !s.retried() && settleStart >= 0 && s.first >= settleStart
            && now - s.first < settleTimeout;
        if (oldest && !s.laterAcks && !settling && now - std::max(s.first, lastAck) >= timeout)
            probing = true;
        // A blackout affects the entire flight. Probe just its left edge
        // until we hear an ACK, instead of resending the full window on
        // every timeout. Never extend the caller's hard first-send limit.
        if (probing && !oldest) return false;
        const int normal = std::min(1200, timeout << std::min(3, s.timeouts));
        const bool expired = !settling && age >= (probing ? std::clamp(timeout, 120, 400) : normal);
        // A single probe covers a small message or lost tail without three
        // later packets. Do not take a congestion cut on speculation alone.
        const bool tail = oldest && samples >= 8 && !settling && !s.retried() && !s.laterAcks
            && now - lastAck >= std::clamp(rtt / 3, 16, 45)
            && age >= std::max(80, rtt + std::max(36, 3 * variation));
        const bool gap = s.laterAcks >= 3 && now - s.gapSince >= reorder
            && age >= std::max(10, rtt / 2);
        const bool resumed = oldest && s.retried() && s.last < resumedAt
            && age >= std::max(40, rtt);
        if (!expired && !gap && !tail && !resumed) return false;
        if (expired) ++s.timeouts;
        else s.early = true;
        if ((expired || gap) && now - lastCut >= timeout) {
            // A few missing packets in a stream that is advancing should
            // not collapse throughput for many RTTs. Back off harder when
            // the timer actually expires without selective ACK progress.
            const int cut = gap ? std::max(1, limit / 8) : limit / 2;
            if (!gap) estimateUntil = 0;
            threshold = limit = std::max(4, limit - cut);
            credits = 0;
            lastCut = now;
        }
        s.laterAcks = 0;
        s.last = now;
        return true;
    }

private:
    // A short train of distinct full-payload acknowledgements estimates
    // serialization rate independently of frame size and capture pauses.
    // Ignore compressed bursts, retransmitted packets and idle intervals.
    void observeDelivery(Time now, int sample)
    {
        if (sample < 16) return;
        if (now >= floorUntil || sample < floorRtt) {
            floorRtt = sample;
            floorUntil = now + 10000;
        }
        if (!trainCount || now - trainLast > 10) {
            trainStart = now;
            trainCount = 0;
        }
        trainLast = now;
        ++trainCount;
        const int span = int(now - trainStart);
        if (span < 12) return;
        if (trainCount >= 5) {
            const int target = std::clamp((trainCount - 1) * floorRtt / span, 4, 96);
            deliveryWindow = now >= estimateUntil ? target : (3 * deliveryWindow + target + 2) / 4;
            estimateUntil = now + 1200;
        }
        trainStart = now;
        trainCount = 1;
    }
    Time trainStart = 0, trainLast = 0, floorUntil = 0, estimateUntil = 0;
    int trainCount = 0, floorRtt = 0, deliveryWindow = 0;
    int limit = 12, threshold = 192, credits = 0, samples = 0;
    int rtt = 80, variation = 20, reorder = 12, ordered = 0;
    bool probing = false;
    int settleTimeout = 0;
    Time lastAck = 0, settleStart = -1;
    Time fineUntil = 0, resumedAt = 0, lastCut = -1000;
};
}
