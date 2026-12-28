#pragma once

#include <QBitArray>
#include <QByteArray>
#include <QList>
#include <algorithm>
#include <cstring>

namespace vfec {
constexpr int Payload = 1088, MaxSize = 4 * 1024 * 1024;

inline int count(int bytes)
{
    return bytes > 0 && bytes <= MaxSize ? (bytes + Payload - 1) / Payload : 0;
}

inline int width(int bytes)
{
    const int n = count(bytes);
    return n ? (bytes + n - 1) / n : 0;
}

inline int groups(int bytes)
{
    const int n = count(bytes);
    return n < 7 ? 0 : std::max(1, (n + 2) / 10);
}

inline QByteArray slice(const QByteArray &frame, int index)
{
    if (frame.size() > MaxSize || index < 0 || index >= count(int(frame.size()))) return {};
    const int w = width(int(frame.size()));
    return frame.mid(index * w, w);
}

inline void xorInto(char *dst, const char *src, int length)
{
    for (int i = 0; i < length; ++i) dst[i] ^= src[i];
}

// The last data packet carries only its real bytes. Its missing suffix is
// implicitly zero for XOR. Consecutive packets belong to different groups.
inline QByteArray parity(const QByteArray &frame, int group)
{
    if (frame.size() > MaxSize || group < 0) return {};
    const int bytes = int(frame.size()), stride = groups(bytes), w = width(bytes);
    if (group >= stride) return {};
    QByteArray result(w, '\0');
    for (int i = group; i < count(bytes); i += stride)
        xorInto(result.data(), frame.constData() + i * w, std::min(w, bytes - i * w));
    return result;
}

class Assembly {
public:
    bool init(int bytes, bool fec)
    {
        *this = {};
        if (!count(bytes)) return false;
        m_data.resize(bytes);
        m_width = width(bytes);
        m_seen.resize(count(bytes));
        if (fec) m_checks.resize(groups(bytes));
        return true;
    }

    bool put(int index, const QByteArray &chunk)
    {
        const int n = int(m_seen.size()), stride = int(m_checks.size());
        if (index < 0 || index >= n + stride) return false;
        if (index < n) {
            if (chunk.size() != length(index)) return false;
            const int offset = index * m_width;
            if (m_seen.testBit(index))
                return !std::memcmp(m_data.constData() + offset, chunk.constData(), length(index));
            std::memcpy(m_data.data() + offset, chunk.constData(), length(index));
            mark(index);
            if (stride) repair(index % stride);
        } else {
            if (chunk.size() != m_width) return false;
            auto &check = m_checks[index - n];
            if (!check.isEmpty()) return check == chunk;
            check = chunk;
            repair(index - n);
        }
        return true;
    }

    bool complete() const { return !m_data.isEmpty() && m_first == m_seen.size(); }
    QByteArray frame() const { return complete() ? m_data : QByteArray{}; }
    int recovered() const { return m_recovered; }

    QList<int> missing(int maxCount) const
    {
        QList<int> result;
        for (int i = m_first; i < m_seen.size() && result.size() < maxCount; ++i)
            if (!m_seen.testBit(i)) result.append(i);
        return result;
    }

private:
    int length(int index) const { return std::min(m_width, int(m_data.size()) - index * m_width); }

    void mark(int index)
    {
        m_seen.setBit(index);
        while (m_first < m_seen.size() && m_seen.testBit(m_first)) ++m_first;
    }

    void repair(int group)
    {
        const auto &check = m_checks.at(group);
        if (check.isEmpty() || complete()) return;
        // At most 17 data packets per group, even for a 4 MiB frame.
        const int stride = int(m_checks.size());
        int gap = -1;
        for (int i = group; i < m_seen.size(); i += stride) {
            if (m_seen.testBit(i)) continue;
            if (gap >= 0) return;
            gap = i;
        }
        if (gap < 0) return;
        char *dst = m_data.data() + gap * m_width;
        const int bytes = length(gap);
        std::memcpy(dst, check.constData(), bytes);
        for (int i = group; i < m_seen.size(); i += stride)
            if (i != gap)
                xorInto(dst, m_data.constData() + i * m_width, std::min(bytes, length(i)));
        mark(gap);
        ++m_recovered;
    }

    QByteArray m_data;
    QBitArray m_seen;
    QList<QByteArray> m_checks;
    int m_width = 0, m_first = 0, m_recovered = 0;
};
}
