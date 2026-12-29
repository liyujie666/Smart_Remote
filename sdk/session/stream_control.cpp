#include <sr/stream_control.h>
#include <sr/wire.h>
#include <cstdlib>

namespace sr::session {
std::optional<VideoSettings> VideoSettings::fromOptions(int height, int fps, int mbps, int mode)
{
    if ((height != 720 && height != 1080 && height != 1440) || fps < 15 || fps > 240
        || mbps < 1 || mbps > 100 || mode < 0 || mode > 2)
        return std::nullopt;
    return VideoSettings{height, fps, mbps * 1000, mode == 0, mode == 2};
}

void StreamControl::reset(VideoSettings settings, bool adaptive)
{
    *this = StreamControl();
    // A non-UI caller must not be able to overflow the budgets or divide by zero.
    settings.fps = std::clamp(settings.fps, 1, 240);
    settings.bitrateKbps = std::clamp(settings.bitrateKbps, 400, 100000);
    m_target = settings;
    m_adaptive = adaptive;
}

int StreamControl::rateAt(int level) const
{
    static constexpr int percent[] = {100, 75, 50, 30, 15, 7, 3};
    return std::max(400, m_target.bitrateKbps * percent[level] / 100);
}

VideoSettings StreamControl::current() const
{
    // Keep desktop text legible while reducing the refresh rate and bit budget.
    static constexpr int height[] = {1440, 1440, 1080, 1080, 720, 540, 360};
    static constexpr int fps[] = {240, 90, 60, 45, 30, 20, 12};
    auto s = m_target;
    s.height = std::min(s.height, height[m_level]);
    s.fps = std::min(s.fps, fps[m_level]);
    s.bitrateKbps = m_rate ? m_rate : rateAt(m_level);
    return s;
}

int StreamControl::window() const
{
    const int base = std::max(0, m_base);
    // Probe a higher rate with less headroom until the path has carried it
    // successfully. A failed probe should not leave a large FIFO to drain.
    const int extra = m_probeRate ? 1 : 2;
    return std::clamp(extra + base * current().fps / 1000, 2, MaxFrames);
}

int StreamControl::flightLimit() const
{
    // Budget the bandwidth-delay product separately from local socket backlog.
    const int budget = current().bitrateKbps * std::clamp(m_base + 60, 60, 300) / 8;
    const int normal = std::clamp(budget, 64 * 1024, 1536 * 1024);
    return m_drainLimit ? std::min(normal, m_drainLimit) : normal;
}

int StreamControl::queueLimit() const
{
    return std::clamp(current().bitrateKbps * 32 / 8, 4 * 1024, 128 * 1024);
}

int StreamControl::audioQueueLimit() const
{
    // Audio can still get through when new video captures are already paused.
    return std::clamp(current().bitrateKbps * 64 / 8, 8 * 1024, 192 * 1024);
}

bool StreamControl::full() const
{
    return pendingCount() >= window() || m_bytes >= flightLimit();
}

bool StreamControl::ready(std::int64_t now, std::int64_t queued) const
{
    if (now < m_next || queued >= queueLimit()) return false;
    if (!full()) return true;
    // An oversized AVC or HEVC picture can consume the entire byte budget until
    // its decode ACK. Allow a single fresh response only after the picture
    // has had time to drain at the target rate and the user has acted.
    if (queued || m_pending.size() != 1 || m_drainLimit || m_probeRate || feedbackLate(now)) return false;
    const auto &front = m_pending.front();
    if (!front.interFrameCodec || !front.feedback || m_lastInput < front.sent || now - m_lastInput > 200)
        return false;
    const int cost = front.bytes * 8 / current().bitrateKbps;
    return cost <= 300 && now - front.sent >= std::max(60, cost);
}

bool StreamControl::stalled(std::int64_t now) const
{
    return !m_pending.empty() && now - m_pending.front().sent > LivenessMs;
}

bool StreamControl::feedbackLate(std::int64_t now) const
{
    if (m_pending.empty()) return false;
    const auto since = std::max(m_pending.front().sent, m_lastAck);
    const int grace = m_base < 0 ? 500 : std::max(300, m_base + std::max(150, m_base / 2));
    return now - since >= grace;
}

bool StreamControl::push(std::int64_t now, int bytes, bool jpeg, bool refinement)
{
    if (bytes <= 0 || bytes > wire::MaxFrame || pendingCount() >= MaxFrames) return false;
    m_pending.push_back({now, bytes, !refinement, !jpeg});
    m_bytes += bytes;
    // A still-image refinement occupies the real send window, but must
    // never add pacing debt when the next interactive frame arrives.
    if (refinement) return true;
    // JPEG has no native rate controller. Pace the next capture according to
    // actual frame bytes; never queue up copies of a stale desktop.
    const auto settings = current();
    if (jpeg) {
        m_next = now + std::min(1000, bytes * 8 / settings.bitrateKbps);
        m_pacedUntil = 0;
    } else if (m_adaptive && (m_base >= 40 || m_level)) {
        // The encoder controls the average video rate. Absorb two normal
        // frames of burst, then briefly defer capture after large IDRs. Never
        // drop a reference frame or charge a long idle period as send credit.
        const int burst = std::max(40, 2000 / settings.fps);
        m_pacedUntil = std::min(now + burst + 60,
            std::max(now, m_pacedUntil) + bytes * 8 / settings.bitrateKbps);
        m_next = m_pacedUntil - burst;
    }
    return true;
}

void StreamControl::Delivery::add(const Frame &frame, std::int64_t now, int typical)
{
    // A picture that clears quickly despite propagation and decode time
    // supplies evidence even when the previous send was a frame period ago.
    // Charge a little extra time for burst credit and millisecond rounding.
    const auto delay = now - frame.sent;
    if (delay >= 0 && frame.bytes >= std::max(2048, typical / 2))
        direct = std::max(direct, int(frame.bytes * 8 / (delay + 12)));
    if (!bytes) {
        firstBytes = frame.bytes;
        firstAck = now;
        firstSent = frame.sent;
    } else {
        // A few small frames can fit in accumulated burst credit. Require
        // a larger-than-normal picture and account for send spacing as well
        // as ACK spacing before treating a peak as evidence of spare capacity.
        const auto span = std::max(now - lastAck, frame.sent - lastSent);
        if (span >= 5 && frame.bytes >= std::max(4096, typical * 3 / 2)) {
            const int kbps = int(frame.bytes * 8 / span);
            fastest = std::max(fastest, kbps);
            if (frame.bytes >= 3 * typical) bulk = std::max(bulk, kbps);
        }
    }
    lastAck = now;
    lastSent = frame.sent;
    bytes += frame.bytes;
}

int StreamControl::Delivery::rate(std::int64_t elapsed) const
{
    // The first ACK is the start of the observation, not delivered bytes
    // within it. Fall back to a whole interval for short bursts.
    const auto whole = bytes * 8 / std::max<std::int64_t>(1, elapsed);
    const auto span = lastAck - firstAck;
    if (span <= 0 || span < elapsed / 3) return int(std::min<std::int64_t>(100000, whole));
    const auto bits = (bytes - firstBytes) * 8;
    // A draining backlog may cover more than an interval of send times.
    // Only cap compressed ACKs when they also exceed the whole-window rate.
    const auto sent = bits / std::max<std::int64_t>(1, lastSent - firstSent);
    const auto kbps = std::min(bits / span, std::max(whole, sent));
    return int(std::min<std::int64_t>(100000, kbps));
}

bool StreamControl::ack(std::int64_t now)
{
    if (m_pending.empty()) return false;
    m_lastAck = now;
    const bool limited = full();
    const auto frame = m_pending.front();
    m_pending.pop_front();
    m_bytes -= frame.bytes;
    // Idle traffic and packets from an earlier profile cannot establish
    // the delay floor or prove that a new profile is sustainable.
    if (!frame.feedback) return true;
    const int ms = int(now - frame.sent);
    if (m_base < 0 || (!m_adaptive && ms < m_base)) m_base = ms;
    m_delay = m_delay < 0 ? ms : (m_delay * 7 + ms + 4) / 8;
    if (m_adaptive && m_times.size() < 512) {
        m_times.push_back(ms);
        const auto s = current();
        m_delivery.add(frame, now, s.bitrateKbps * 125 / s.fps);
        if (limited) ++m_limited;
    }
    return true;
}

void StreamControl::sample(std::int64_t now, std::int64_t queued, std::int64_t elapsed)
{
    if (!m_adaptive) return;
    // ACKs include network, scheduling and decoding. A steady 230 ms path
    // is not congested just because a LAN can return an ACK in 10 ms.
    std::sort(m_times.begin(), m_times.end());
    const int count = int(m_times.size());
    const int low = count ? m_times[count / 5] : 0;
    const int median = count ? m_times[count / 2] : 0;
    const int base = std::max(m_base, 0);
    const int margin = std::clamp(base / 2, 70, 180);
    const auto s = current();
    const auto delivery = m_delivery;
    const int delivered = delivery.rate(elapsed);
    const bool active = count >= 6 && delivery.lastAck - delivery.firstAck >= elapsed / 2;
    const bool limited = count >= 3 && m_limited * 4 >= count;
    const bool backedUp = limited && (median > base + margin ||
        (m_limited * 2 >= count && low > base + margin / 2));
    const bool stalled = m_pending.size() >= 2
        && now - m_pending.front().sent > std::max(400, base + 3 * margin);
    // A single low-fps picture can exceed the socket pacing threshold.
    // It should pause admissions but not count as a queue of stale frames.
    const int typical = s.bitrateKbps * 125 / s.fps;
    const bool blocked = queued >= std::max(queueLimit(), typical * 3 / 2) || stalled;
    // Even a few separated ACKs can be meaningful at very low bandwidth
    // if large frames are actually queued behind them.
    const bool largeFrames = !active && count >= 2 && delivery.bytes >= 32768 &&
        delivery.lastAck - delivery.firstAck >= elapsed / 3 && (blocked || m_limited * 2 >= count);
    // If a rate cut didn't move even the lower quintile, a route/scheduling
    // change may have raised the delay floor. Relearn it instead of repeatedly
    // shrinking the window for the same stable delay.
    const bool rebase = !blocked && m_beforeCut && !m_settle && count >= 3
        && low >= m_beforeCut * 9 / 10 && low <= m_beforeCut * 11 / 10 && median - low < margin / 2;
    // On a short RTT path a full window can throttle capture well before
    // the absolute delay threshold is crossed. A slow source on its own
    // is not evidence. Account for the ACK window's own high-RTT ceiling.
    const int feasible = std::min(s.fps, 1000 * window() / std::max(1, base));
    const bool starved = active && limited && count * 1000 < feasible * elapsed * 3 / 4
        && delivery.bytes * 5 >= 4LL * count * typical && delivered < s.bitrateKbps * 4 / 5;
    // Be stricter on speculative trials. Do not attribute a low capture
    // rate to saturation when larger pictures are still clearing quickly.
    // Round the expected count to the nearest frame: at 20 fps a 96%
    // threshold is 19 pictures, not a requirement to deliver all 20.
    const bool probeLimited = m_probeRate && active && limited &&
        (median > base + 25 || (count * 1000 + 500 < feasible * elapsed * (m_climbing ? 90 : 96) / 100
                               && delivered < s.bitrateKbps * 95 / 100
                               && delivery.bulk < s.bitrateKbps * 5 / 4
                               && delivery.fastest < s.bitrateKbps * 3 / 2));
    const bool pressure = blocked || probeLimited || ((backedUp || starved ||
        (largeFrames && delivered < s.bitrateKbps / 2)) && !rebase);
    const bool healthy = count && !pressure && queued < std::max(queueLimit() / 2, typical)
        && median <= base + margin;
    // Follow the lower quintile rather than a single lifetime minimum.
    // Never expand the in-flight window to accommodate a growing queue.
    if (rebase) {
        m_base = low;
        m_climbing = true;
    } else if (active && low < base / 2) m_base = low; // Discard a costly startup IDR.
    else if (count && low < base) m_base = (base + low) / 2;
    else if (count && !pressure)
        m_base += std::min(count < 3 ? 5 : 25, (low - base + 2) / 4);
    // Drain a severe backlog immediately, even while collecting evidence
    // for a profile change. The temporary cap expires at the next sample.
    m_drainLimit = (backedUp || largeFrames) && !rebase && median > base + 2 * margin && delivered > 0
        ? int(std::clamp<std::int64_t>(1LL * delivered * (base + 2 * margin) / 8, 8192, 1536 * 1024)) : 0;
    m_delivery = {};
    m_times.clear();
    m_limited = 0;

    // Old frames may still be in flight after a live rate change. A resize
    // or unsupported change can also send an IDR. Allow one sample to settle.
    if (m_settle) {
        --m_settle;
        // apply() excludes all old-profile ACKs. Count one clean window
        // towards confirmation, without acting on a transition alone.
        if (m_probeRate && m_climbing && active && !pressure && median <= base + 15 &&
            queued < queueLimit() / 2 && delivered >= m_probeRate * 6 / 5) m_good = 1;
        // A short improvement can disappear while climbing. If delivery
        // collapses below even the previous rate and delay grows, carry
        // this first warning into the next sample instead of losing it.
        if (m_probeRate && pressure && active && limited && median > base + margin &&
            delivered < m_probeRate * 3 / 4) {
            m_bad = 1;
            m_recent = delivered;
        }
        if (m_level && !m_probeRate && active && healthy) m_cruiseDelay = low;
        return;
    }
    m_beforeCut = 0;
    m_bad = pressure ? m_bad + 1 : 0;
    const bool loaded = pressure && ((active && (limited || blocked)) || largeFrames);
    // The first congested interval often straddles a capacity change.
    const bool consistent = m_recent && std::abs(delivered - m_recent) <= delivered / 8;
    const int observed = loaded ? (consistent ? (delivered + m_recent) / 2 : delivered) : 0;
    m_recent = loaded ? delivered : 0;
    if (m_bad >= (m_level < 3 || m_probeRate ? 2 : 3)) {
        // AVC and HEVC can undershoot the per-picture target. Allow a small
        // correction based on actual picture sizes, never on low fps alone.
        const int scale = active && !s.jpegOnly
            ? int(std::clamp<std::int64_t>(100LL * typical * count / delivery.bytes, 100, 125)) : 100;
        cut(observed, backedUp ? median : 0, scale);
        return;
    }
    // A trial alternating between one bad and one good interval must not
    // occupy the reduced window indefinitely. Idle periods do not count.
    if (m_probeRate && (active || pressure) && ++m_trialSamples > 8) {
        cut(0, 0, 100);
        return;
    }
    if (healthy) recover(active, delivery, delivered, low, median);
    else {
        // Keep the ordinary probe timer across pauses, but require fresh
        // consecutive evidence for faster upgrades.
        if (count || pressure || !m_pending.empty()) m_good = 0;
        m_headroom = m_improving = 0;
    }
}

int StreamControl::levelFor(int kbps) const
{
    // Absolute thresholds prevent a 24 or 100 Mbps preset from reducing
    // the desktop to 360p on a link capable of 1080p. Keep low presets low.
    if (kbps >= m_target.bitrateKbps) return 0;
    static constexpr int boundaries[] = {10000, 5200, 2400, 1200, 600};
    int level = 1;
    while (level < 6 && kbps <= std::min(boundaries[level - 1],
                  (rateAt(level) + rateAt(level + 1)) / 2)) ++level;
    return level;
}

void StreamControl::apply(int level, int kbps)
{
    m_level = level;
    m_rate = level ? kbps : 0;
    for (auto &frame : m_pending) frame.feedback = false;
    m_good = m_bad = m_recent = m_headroom = m_busySamples = 0;
    m_improving = m_trialSamples = 0;
    m_cruiseDelay = -1;
    m_settle = 1;
}

void StreamControl::cut(int delivered, int median, int scale)
{
    const auto rate = current().bitrateKbps;
    m_beforeCut = median;
    m_climbing = false;
    // Keep the cooldown even when the path fell below the pre-trial rate.
    m_retry = m_probeRate ? 2 * ProbeInterval : ProbeInterval;
    if (m_probeRate) {
        if (!delivered || delivered * 10 >= m_probeRate * 9) {
            // A partial recovery can carry more than the old profile, but
            // less than the trial. Keep only the demonstrated improvement.
            m_failedRate = rate;
            m_beforeCut = 0;
            if (rate >= m_probeRate + 200 && delivered >= m_probeRate * 5 / 4) {
                const int budget = std::min(rate - 100, (delivered * 9 + 500) / 1000 * 100);
                m_capacity = delivered;
                apply(levelFor(budget), budget);
            } else {
                apply(m_probeLevel, m_probeRate);
            }
            m_probeRate = 0;
            return;
        }
        m_probeRate = 0;
    }
    m_failedRate = 0;
    if (delivered > 0) {
        // Quantize to avoid retuning the encoder on measurement noise.
        // Reserve 10% of delivery, then convert payload to encoder target.
        m_capacity = delivered;
        const int kbps = std::min(delivered * scale / 100, rate);
        const int budget = std::max(400, std::min(rate - 100, (kbps * 9 + 500) / 1000 * 100));
        apply(levelFor(budget), budget);
    } else if (m_capacity) {
        const int budget = std::max(400, rate * 3 / 4);
        apply(levelFor(budget), budget);
    } else {
        // Socket pressure with no usable delivery samples. Preserve the
        // ordinary discrete fallback and never increase the current rate.
        const int level = std::min(6, m_level + 1);
        apply(level, std::min(rate, level == 6 ? 400 : rateAt(level)));
    }
}

void StreamControl::recover(bool active, const Delivery &delivery, int delivered, int low, int median)
{
    if (!m_level && !m_probeRate) return;
    bool cautious = false;
    ++m_good;
    if (m_probeRate) {
        // Timed probes must survive several consecutive windows before
        // changing resolution or opening the next step.
        if (m_good < (active && m_climbing ? 2 : 6)) return;
        // An encoder request can be much higher than the actual payload.
        // Only continue an accelerated climb when the step carried more data.
        cautious = !m_climbing;
        const int reference = m_climbing ? m_probeRate : std::max(m_probeRate, m_capacity);
        m_climbing = active && delivered >= reference * 11 / 10;
        m_probeRate = 0;
        m_retry = ProbeInterval;
        m_failedRate = 0;
        m_level = levelFor(current().bitrateKbps);
        if (!m_level) {
            m_capacity = 0;
            return;
        }
    }
    if (!m_capacity) {
        // No measured bottleneck (e.g. a temporarily blocked socket).
        if (m_good >= 5) apply(m_level - 1, 0);
        return;
    }
    const auto s = current();
    const int rate = s.bitrateKbps;
    // During cooldown, repeating the measurement behind a rejected step
    // cannot trigger another jump. New, stronger evidence still can.
    const int reference = std::max({rate, m_capacity, m_failedRate});
    const bool loaded = active && delivered >= rate / 2;
    if (loaded && (m_cruiseDelay < 0 || (m_failedRate && m_good <= 2 && low < m_cruiseDelay)))
        m_cruiseDelay = low;
    // A few newly tiny pictures can lower the quintile without helping
    // normal pictures. Require the middle of the distribution to follow.
    const int improvement = m_cruiseDelay - low;
    const bool shifted = median <= m_cruiseDelay - std::max(4, 160 / s.fps);
    // A drop far larger than an entire frame period may just be a route
    // change. Without supporting byte measurements allow only a small trial.
    const bool faster = delivery.direct >= reference * 8 / 5 || delivery.fastest >= reference * 2
        || delivery.bulk >= reference * 3 / 2
        || (shifted && improvement >= std::max(10, 400 / s.fps) && improvement <= 1500 / s.fps);
    m_headroom = loaded && faster ? m_headroom + 1 : 0;
    // A smaller but sustained delay drop only justifies a same-size trial.
    // Do not spend that signal again during the failed-probe cooldown.
    m_improving = loaded && median < m_cruiseDelay && improvement >= std::max(5, 240 / s.fps)
        ? m_improving + 1 : 0;
    if (delivery.bulk && !faster) ++m_busySamples;
    const bool room = loaded && (m_headroom >= 2 || (m_climbing && m_good >= 2));
    const bool trial = !faster && m_improving >= 6 && (!m_failedRate || m_good >= 10);
    if (!room && !trial && (m_good < m_retry || (m_busySamples >= 2 && m_good < 45))) return;
    // A successful small trial alone doesn't demonstrate twice the current
    // capacity. Limit its follow-up to 50% and keep the longer confirmation.
    const int increment = room ? (cautious ? rate / 2 : rate) : std::max(100, rate / 4);
    const int next = std::min(m_target.bitrateKbps, rate + increment);
    m_probeLevel = m_level;
    m_probeRate = rate;
    m_climbing = room && !cautious;
    apply(room ? levelFor(next) : m_level, next);
}
}
