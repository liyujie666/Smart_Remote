#include "streamcontrol.h"
#include <algorithm>

void StreamControl::reset(codec::VideoSettings settings, bool adaptive)
{
    *this = StreamControl();
    configure(settings, adaptive);
}

void StreamControl::configure(codec::VideoSettings settings, bool adaptive)
{
    m_target = settings;
    m_adaptive = adaptive;
    m_good = m_level = m_acks = m_slow = 0;
    m_next = 0;
}

codec::VideoSettings StreamControl::current() const
{
    static constexpr int percent[] = {100, 75, 50, 30, 15, 7, 3};
    static constexpr int height[] = {1440, 1440, 1080, 900, 720, 540, 360};
    static constexpr int fps[] = {240, 120, 60, 45, 30, 20, 12};
    auto s = m_target;
    s.height = std::min(s.height, height[m_level]);
    s.fps = std::min(s.fps, fps[m_level]);
    s.bitrateKbps = std::max(400, s.bitrateKbps * percent[m_level] / 100);
    return s;
}

int StreamControl::window() const
{
    // Keep roughly a base RTT's worth of frames in flight, never chase a
    // growing queue by opening the window further.
    const int base = m_delay < 0 ? 0 : m_base;
    return std::clamp(2 + base * current().fps / 1000, 2, MaxFrames);
}

bool StreamControl::ready(qint64 now, qint64 queued) const
{
    const int budget = current().bitrateKbps * std::clamp(m_base + 40, 50, 200) / 8;
    return now >= m_next && m_pending.size() < window()
        && m_bytes < std::clamp(budget, 192 * 1024, 1536 * 1024)
        && queued < std::clamp(budget / 2, 48 * 1024, 256 * 1024);
}

bool StreamControl::stalled(qint64 now) const
{
    return !m_pending.isEmpty() && now - m_pending.head().sent > 10000;
}

bool StreamControl::push(qint64 now, int bytes, bool jpeg)
{
    if (m_pending.size() >= MaxFrames) return false;
    m_pending.enqueue({now, bytes});
    m_bytes += bytes;
    // JPEG has no native rate controller. Pace the next capture according to
    // actual frame bytes; never queue up copies of a stale desktop.
    if (jpeg)
        m_next = now + std::min(1000, bytes * 8 / current().bitrateKbps);
    return true;
}

bool StreamControl::ack(qint64 now)
{
    if (m_pending.isEmpty()) return false;
    const auto frame = m_pending.dequeue();
    m_bytes -= frame.bytes;
    const int ms = int(now - frame.sent);
    m_base = std::min(m_base, ms);
    m_delay = m_delay < 0 ? ms : (m_delay * 7 + ms + 4) / 8;
    ++m_acks;
    if (ms > m_base + 55 || ms > 200) ++m_slow;
    return true;
}

void StreamControl::sample(qint64 now, qint64 queued)
{
    if (!m_adaptive) return;
    const bool delayed = !m_pending.isEmpty() && now - m_pending.head().sent >
        std::clamp(m_base + 90, 120, 250);
    if (queued > 128 * 1024 || delayed || (m_slow && 3 * m_slow >= m_acks)) {
        m_level = std::min(6, m_level + 1);
        m_good = 0;
    } else if (m_acks && !m_slow && queued < 32768) {
        if (++m_good >= 5) {
            m_level = std::max(0, m_level - 1);
            m_good = 0;
        }
    } else {
        m_good = 0;
    }
    m_acks = m_slow = 0;
}
