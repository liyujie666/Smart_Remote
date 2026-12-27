#pragma once

#include <sr/wire.h>
#include <algorithm>
#include <array>
#include <cstdlib>

namespace sr::ima {
// IMA ADPCM. Every packet contains two independent predictor/index pairs, so
// dropping a packet during congestion does not corrupt the following one.
inline constexpr int Step[] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
    598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
    2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767
};
inline constexpr int Adjust[] = {-1, -1, -1, -1, 2, 4, 6, 8};
inline constexpr int MaxIndex = sr::wire::MaxAudioIndex;
static_assert(std::size(Step) == MaxIndex + 1);

struct Predictor {
    int value = 0, index = 0;

    std::int16_t apply(int code)
    {
        const int step = Step[index];
        int change = step >> 3;
        if (code & 4) change += step;
        if (code & 2) change += step >> 1;
        if (code & 1) change += step >> 2;
        value = std::clamp(value + ((code & 8) ? -change : change), -32768, 32767);
        index = std::clamp(index + Adjust[code & 7], 0, MaxIndex);
        return std::int16_t(value);
    }

    int encode(std::int16_t sample)
    {
        int code = sample < value ? 8 : 0;
        int diff = std::abs(sample - value);
        const int step = Step[index];
        if (diff >= step) { code |= 4; diff -= step; }
        if (diff >= step >> 1) { code |= 2; diff -= step >> 1; }
        if (diff >= step >> 2) code |= 1;
        apply(code);
        return code;
    }
};

using Pcm = std::array<std::int16_t, wire::AudioFrames * 2>;

inline bool decode(wire::Bytes packet, Pcm &pcm)
{
    if (!wire::validAudio(packet)) return false;
    Predictor state[2];
    for (int ch = 0; ch < 2; ++ch) {
        const auto pos = 3 * ch;
        pcm[ch] = std::int16_t(packet[pos] | (packet[pos + 1] << 8));
        state[ch] = {pcm[ch], packet[pos + 2]};
    }
    for (int i = 1; i < wire::AudioFrames; ++i) {
        const auto pair = packet[5 + i];
        pcm[2 * i] = state[0].apply(pair & 15);
        pcm[2 * i + 1] = state[1].apply(pair >> 4);
    }
    return true;
}
} // namespace sr::ima
