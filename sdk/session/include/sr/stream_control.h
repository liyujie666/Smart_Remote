#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace sr::session {
inline constexpr int LivenessMs = 10000;
inline constexpr int ConsentSeconds = 30;

struct VideoSettings {
    int height = 1080;
    int fps = 60;
    int bitrateKbps = 12000;
    bool hardware = true;
    bool jpegOnly = false;
    bool operator==(const VideoSettings &) const = default;

    static std::optional<VideoSettings> fromOptions(int height, int fps, int mbps, int mode);
};

// Time values in ms from a monotonic clock. The reliable stream keeps ACKs
// ordered, so each ACK retires the oldest frame on both endpoints.
class StreamControl {
public:
    static constexpr int MaxFrames = 12;
    void reset(VideoSettings settings, bool adaptive);
    VideoSettings target() const { return m_target; }
    VideoSettings current() const;
    bool adaptive() const { return m_adaptive; }
    int level() const { return m_level; }
    // Last constrained video delivery estimate, zero if unknown or recovered.
    int estimatedKbps() const { return m_capacity; }
    int delay() const { return m_delay; }
    int window() const;
    int audioQueueLimit() const;
    int pacingWait(std::int64_t now) const { return int(std::max<std::int64_t>(0, m_next - now)); }
    int pendingCount() const { return int(m_pending.size()); }
    bool ready(std::int64_t now, std::int64_t queued) const;
    // Only locally authorized, actionable input may request a fresher capture.
    void noteInput(std::int64_t now) { m_lastInput = now; }
    // Temporary pause of bulk/expiring traffic, independent of the fatal
    // liveness deadline. An idle desktop has no outstanding picture.
    bool feedbackLate(std::int64_t now) const;
    bool stalled(std::int64_t now) const;
    bool push(std::int64_t now, int bytes, bool jpeg, bool refinement = false);
    bool ack(std::int64_t now);
    void sample(std::int64_t now, std::int64_t queued, std::int64_t elapsed = 1000);
private:
    int flightLimit() const;
    int queueLimit() const;
    bool full() const;
    struct Frame { std::int64_t sent; int bytes; bool feedback, interFrameCodec; };
    struct Delivery {
        std::int64_t bytes = 0;
        std::int64_t firstAck = 0, lastAck = 0, firstSent = 0, lastSent = 0;
        int firstBytes = 0, fastest = 0, bulk = 0, direct = 0;
        void add(const Frame &frame, std::int64_t now, int typical);
        int rate(std::int64_t elapsed) const;
    };
    int rateAt(int level) const;
    int levelFor(int kbps) const;
    void apply(int level, int kbps);
    void cut(int delivered, int median, int scale);
    void recover(bool active, const Delivery &delivery, int delivered, int low, int median);
    std::deque<Frame> m_pending;
    VideoSettings m_target;
    std::int64_t m_next = 0, m_pacedUntil = 0;
    std::int64_t m_lastAck = 0;
    int m_bytes = 0, m_drainLimit = 0, m_level = 0, m_delay = -1, m_base = -1;
    std::vector<int> m_times;
    Delivery m_delivery;
    int m_limited = 0, m_good = 0, m_bad = 0, m_settle = 0;
    int m_beforeCut = 0, m_capacity = 0, m_rate = 0, m_recent = 0;
    static constexpr int ProbeInterval = 30;
    int m_probeRate = 0, m_probeLevel = 0, m_retry = ProbeInterval, m_failedRate = 0;
    int m_headroom = 0, m_improving = 0, m_busySamples = 0, m_trialSamples = 0;
    int m_cruiseDelay = -1;
    bool m_climbing = false;
    bool m_adaptive = true;
    std::int64_t m_lastInput = -1;
};
}
