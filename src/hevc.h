#pragma once

#include <QByteArrayView>

namespace codec {
// Inspect the prefix only. The hardware decoder validates the slice payload.
// The single-layer stream starts on an IDR, never on an open-GOP CRA.
struct HevcPicture {
    bool idr = false;
    QByteArrayView parameterSets;
    qsizetype afterAud = 0;
};

inline bool hevcPicture(QByteArrayView bytes, HevcPicture &picture)
{
    picture = {};
    qsizetype begin = 0, start = 0;
    int expected = 32; // VPS, SPS, PPS
    const QByteArrayView prefix("\0\0\1", 3);
    if (!bytes.startsWith(prefix) && !bytes.startsWith(QByteArrayView("\0\0\0\1", 4))) return false;
    for (;;) {
        const auto pos = begin + (bytes[begin + 2] ? 3 : 4);
        if (pos + 2 >= bytes.size() || (bytes[pos] & 0x81) || (bytes[pos + 1] & 0xf8) ||
            !(bytes[pos + 1] & 7)) return false;
        const int type = (bytes[pos] >> 1) & 63;
        if (type <= 31) {
            if (!(bytes[pos + 2] & 0x80)) return false; // first_slice_segment_in_pic_flag
            if (type <= 1) return expected == 32;
            if ((type != 19 && type != 20) || (expected != 32 && expected != 35)) return false;
            picture.idr = true;
            return true;
        }
        auto next = bytes.indexOf(prefix, pos + 2);
        if (next < 0) return false;
        if (!bytes[next - 1]) --next;
        if (next <= pos + 2) return false;
        if (type <= 34) {
            // Match the Android client's limit on each parameter set.
            if (type != expected || next - pos > 4096) return false;
            ++expected;
            if (type == 32) start = begin;
            if (type == 34) picture.parameterSets = bytes.sliced(start, next - start);
        } else if (type == 35) {
            if (begin) return false; // The access unit delimiter, if present, must be first.
            picture.afterAud = next;
        } else if (expected != 32 && expected != 35) {
            return false; // Keep only the contiguous parameter sets for recovery.
        }
        begin = next;
    }
}
}
