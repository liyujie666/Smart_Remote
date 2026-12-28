#pragma once

#include "video.h"
#include <utility>

namespace codec {
// Only the decoder thread mutates the queue. Each GUI callback carries a
// ticket for its own frame. A newer successful conversion can retire an
// optional ticket before the GUI claims it, freeing its GPU slot or RGB image.
class DisplayQueue {
public:
    struct Ticket {
        DisplayFrame retained;
        std::weak_ptr<const DisplayFrame> candidate;

        DisplayFrame claim() const
        {
            if (auto ready = candidate.lock()) return *ready;
            return retained;
        }
    };

    QSize skipSize(bool newerQueued, qint64 nowMs) const
    {
        return newerQueued && !required(nowMs) ? m_size : QSize{};
    }

    // Call only after successful decode. An empty frame advanced references
    // without converting, so retain the last completed candidate.
    Ticket complete(DisplayFrame frame, qint64 nowMs)
    {
        if (frame.isNull()) {
            ++m_optional;
            return {};
        }
        m_candidate.reset();
        if (frame.size() != m_size || required(nowMs)) {
            m_size = frame.size();
            m_last = nowMs;
            m_optional = 0;
            return {std::move(frame), {}};
        }
        ++m_optional;
        m_candidate = std::make_shared<const DisplayFrame>(std::move(frame));
        return {{}, m_candidate};
    }

private:
    // Bound both kinds of suppression together. A continuous backlog must
    // still publish at least every third picture, or sooner for slow decodes.
    bool required(qint64 nowMs) const { return m_last < 0 || nowMs - m_last >= 16 || m_optional >= 2; }
    QSize m_size;
    qint64 m_last = -1;
    int m_optional = 0;
    std::shared_ptr<const DisplayFrame> m_candidate;
};
}
