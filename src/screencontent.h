#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace codec {
// Inspect the encoder's own 8-bit studio-range Y plane. No original desktop
// pixels are retained. Padding and incomplete tiles stay untouched.
class ScreenContent {
public:
    void process(std::uint8_t *y, int width, int height, int stride, int kbps, int fps, bool reduced)
    {
        if (!y || width < W || height < H || stride < width || fps <= 0) return;
        const int bpp = int(1000000LL * kbps / (1LL * width * height * fps));
        // In thousandths of a bit per pixel. At ample bitrates native-size
        // text needs no extra contrast. Downsampling attenuates thin strokes.
        const int gain = reduced ? 2 : bpp <= 60 ? 1 : 0;
        int letters = 0;
        const int tiles = (width / W) * (height / H);
        for (int row = 0; row + H <= height; row += H) {
            for (int x = 0; x + W <= width; x += W) {
                auto block = y + row * stride + x;
                const int sign = polarity(block, stride);
                if (!sign) continue;
                ++letters;
                if (gain) enhance(block, stride, sign, gain);
            }
        }
        // Require sustained coverage. Isolated captions and icons do not
        // justify keeping a whole desktop at a higher resolution.
        if (letters * 5 >= tiles) confidence = std::min(12, confidence + 1);
        else confidence = std::max(0, confidence - 1);
        if (confidence >= 6) text = true;
        if (!confidence) text = false;
    }

    bool textDesktop() const { return text; }

private:
    static constexpr int W = 32, H = 16;
    int confidence = 0;
    bool text = false;

    static int polarity(const std::uint8_t *block, int stride)
    {
        // Sample 64 adjacent pairs. Require both hard edges and a large
        // flat background of one polarity. Reject ramps and dense texture.
        int dark = 0, light = 0, edges = 0;
        for (int i = 0; i < 4; ++i) {
            // Consecutive pairs see both edge alignments, even for two-pixel
            // strokes. Alternate tile halves and overlap at the middle.
            const auto p = block + (4 * i + 1) * stride + (i % 2 ? W / 2 - 1 : 0);
            for (int j = 0; j < W / 2; ++j) {
                const int a = p[j], b = p[j + 1];
                const int diff = std::max(a, b) - std::min(a, b);
                edges += diff >= 40;
                dark += (diff <= 5) & (a <= 76);
                light += (diff <= 5) & (a >= 175);
            }
        }
        if (edges < 3) return 0;
        return dark >= 32 ? 1 : light >= 32 ? -1 : 0;
    }

    static void enhance(std::uint8_t *block, int stride, int sign, int gain)
    {
        // Four small tables keep contrast mapping out of the pixel loop.
        // Black, white, the background range and chroma remain untouched.
        static constexpr auto curves = [] {
            std::array<std::array<std::uint8_t, 256>, 4> table{};
            for (int n = 0; n < 4; ++n) {
                const bool dark = n % 2 == 0;
                const int strength = 1 + n / 2;
                for (int v = 0; v < 256; ++v) {
                    const int ink = dark ? v - 76 : 175 - v;
                    const int delta = std::clamp(ink * strength / 8, 0, strength * 13);
                    table[n][v] = v <= 16 || v >= 235 ? v :
                        std::clamp(dark ? v + delta : v - delta, 16, 235);
                }
            }
            return table;
        }();
        const auto &curve = curves[2 * (gain - 1) + (sign < 0)];
        for (int i = 0; i < H; ++i) {
            auto p = block + i * stride;
            for (int j = 0; j < W; ++j) p[j] = curve[p[j]];
        }
    }
};
}
