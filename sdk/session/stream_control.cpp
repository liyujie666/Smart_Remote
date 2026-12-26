#include <sr/stream_control.h>
#include <sr/wire.h>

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

VideoSettings StreamControl::current() const
{
    static constexpr int percent[] = {100, 75, 50, 30, 15, 7, 3};
    // Keep desktop text legible while reducing the refresh rate and bit budget.
    static constexpr int height[] = {1440, 1440, 1080, 1080, 720, 540, 360};
    static constexpr int fps[] = {240, 90, 60, 45, 30, 20, 12};
    auto s = m_target;
    s.height = std::min(s.height, height[m_level]);
    s.fps = std::min(s.fps, fps[m_level]);
    s.bitrateKbps = std::max(400, s.bitrateKbps * percent[m_level] / 100);
    return s;
}

int StreamControl::window() const
{
    const int base = std::max(0, m_base);
    // Probe a higher rate with less headroom until the path has carried it
    // successfully. A failed probe should not leave a large FIFO to drain.
    const int extra = m_sinceProbe >= 0 ? 1 : 2;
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
    return now >= m_next && !full() && queued < queueLimit();
}

bool StreamControl::stalled(std::int64_t now) const
{
    return !m_pending.empty() && now - m_pending.front().sent > LivenessMs;
}

bool StreamControl::push(std::int64_t now, int bytes, bool jpeg)
{
    if (bytes <= 0 || bytes > wire::MaxFrame || pendingCount() >= MaxFrames) return false;
    m_pending.push_back({now, bytes});
    m_bytes += bytes;
    // JPEG has no native rate controller. Pace the next capture according to
    // actual frame bytes; never queue up copies of a stale desktop.
    const auto settings = current();
    if (jpeg) {
        m_next = now + std::min(1000, bytes * 8 / settings.bitrateKbps);
        m_pacedUntil = 0;
    } else if (m_adaptive && (m_base >= 40 || m_level)) {
        // The encoder controls the average H.264 rate. Absorb two normal
        // frames of burst, then briefly defer capture after large IDRs. Never
        // drop a reference frame or charge a long idle period as send credit.
        const int burst = std::max(40, 2000 / settings.fps);
        m_pacedUntil = std::min(now + burst + 60,
            std::max(now, m_pacedUntil) + bytes * 8 / settings.bitrateKbps);
        m_next = m_pacedUntil - burst;
    }
    return true;
}

bool StreamControl::ack(std::int64_t now)
{
    if (m_pending.empty()) return false;
    const bool limited = full();
    const auto frame = m_pending.front();
    m_pending.pop_front();
    m_bytes -= frame.bytes;
    const int ms = int(now - frame.sent);
    if (m_base < 0 || (!m_adaptive && ms < m_base)) m_base = ms;
    m_delay = m_delay < 0 ? ms : (m_delay * 7 + ms + 4) / 8;
    if (m_adaptive && m_times.size() < 512) {
        m_times.push_back(ms);
        m_ackedBytes += frame.bytes;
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
    const bool limited = count >= 3 && m_limited * 4 >= count;
    const bool backedUp = limited && (median > base + margin ||
        (m_limited * 2 >= count && low > base + margin / 2));
    const bool stalled = m_pending.size() >= 2
        && now - m_pending.front().sent > std::max(400, base + 3 * margin);
    const bool blocked = queued >= queueLimit() || stalled;
    // If a rate cut didn't move even the lower quintile, a route/scheduling
    // change may have raised the delay floor. Relearn it instead of repeatedly
    // shrinking the window for the same stable delay.
    const bool rebase = !blocked && m_beforeCut && !m_settle && count >= 3
        && low >= m_beforeCut * 9 / 10 && low <= m_beforeCut * 11 / 10 && median - low < margin / 2;
    const bool pressure = blocked || (backedUp && !rebase);
    const bool healthy = count && !pressure && queued < queueLimit() / 2
        && median <= base + margin;
    // Follow the lower quintile rather than a single lifetime minimum.
    // Never expand the in-flight window to accommodate a growing queue.
    if (rebase) m_base = low;
    else if (count && low < base) m_base = (base + low) / 2;
    else if (count && !pressure)
        m_base += std::min(count < 3 ? 5 : 25, (low - base + 2) / 4);
    const auto delivered = m_ackedBytes * 8 / std::max<std::int64_t>(1, elapsed);
    // Drain a severe backlog immediately, even while collecting evidence
    // for a profile change. The temporary cap expires at the next sample.
    m_drainLimit = backedUp && !rebase && median > base + 2 * margin && delivered > 0
        ? int(std::clamp<std::int64_t>(delivered * (base + 2 * margin) / 8, 8192, 1536 * 1024)) : 0;
    m_ackedBytes = 0;
    m_times.clear();
    m_limited = 0;

    // A profile change recreates the encoder and sends an IDR. Let the old
    // frames drain before judging the new profile.
    if (m_settle) {
        --m_settle;
        return;
    }
    m_beforeCut = 0;
    if (m_sinceProbe >= 0 && count && ++m_sinceProbe > 5) {
        m_probeInterval = 5;
        m_sinceProbe = -1;
    }
    m_bad = pressure ? m_bad + 1 : 0;
    // Desktop interaction is intermittent. Idle periods neither restore
    // quality on their own nor erase evidence from previous short scrolls.
    if (healthy) ++m_good;
    else if (count || pressure || !m_pending.empty()) m_good = 0;
    if (m_level < 6 && m_bad >= (m_level < 3 ? 2 : 3)) {
        if (backedUp) m_beforeCut = median;
        ++m_level;
        // Use measured video goodput only with sustained feedback pressure.
        // A still desktop or slow CPU alone must never imply a bandwidth cap.
        // Additional evidence is required before going below 1080p.
        if (backedUp && count >= 6 && delivered > 0)
            while (m_level < 3 && current().bitrateKbps > delivered * 11 / 10) ++m_level;
        // A failed upward probe should not cause repeated encoder restarts.
        if (m_sinceProbe >= 0) m_probeInterval = std::min(40, m_probeInterval * 2);
        m_sinceProbe = -1;
    } else if (m_level && m_good >= m_probeInterval) {
        --m_level;
        m_sinceProbe = 0;
    } else return;
    m_good = m_bad = 0;
    m_settle = 1;
}
}
