#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace sr::wire {
inline constexpr std::uint16_t Port = 45873;
inline constexpr int HeaderSize = 8;
inline constexpr int MaxFrame = 4 * 1024 * 1024;
inline constexpr int MaxVideoBackup = 8 + MaxFrame; // sequence followed by one complete frame
inline constexpr int MaxFile = 16393;
inline constexpr int ClipboardHeader = 13; // epoch, format, total length, byte offset
inline constexpr int MaxClipboardChunk = 16 * 1024; // including header
static_assert(MaxClipboardChunk <= MaxFile); // host receive buffer budget
inline constexpr int MaxTextBytes = 2048; // 1024 UTF-16 code units, big endian
inline constexpr int AudioFrames = 480; // 10 ms at 48 kHz, stereo IMA ADPCM
inline constexpr int AudioBytes = 6 + AudioFrames - 1;
inline constexpr int MaxAudioIndex = 88;

using Bytes = std::span<const std::uint8_t>;
using Header = std::array<std::uint8_t, HeaderSize>;

// Only negotiated HEVC access units carry a tag. Legacy AVC (Annex B)
// and JPEG keep their original bytes. The tag counts toward MaxFrame.
inline constexpr std::array<std::uint8_t, 4> HevcPrefix{'H', 'E', 'V', 'C'};
bool isHevcFrame(Bytes frame);

enum class Type : std::uint8_t {
    Grant = 1, Deny, Frame, FrameAck, Input, Release, Ping, Pong, InputBlocked,
    Audio, File, AudioStopped, DisplayLimit, DesktopMode, DesktopResult,
    HostVersion, RequestUpdate, UpdateStatus, Restart, RestartAck, Text,
    DesktopLock = 22, // negotiated host-to-viewer state: 0 available, 1 locked
    // Negotiated desktop P2P extensions only.
    ControlKey = 23, ControlFallback = 24,
    VideoKey = 25, VideoIndex = 26, VideoRepair = 27, VideoBackup = 28,
    VideoFallback = 29, // Negotiated viewer-to-host request to retire HEVC.
    ClipboardState = 30, ClipboardChunk = 31, // negotiated desktop control only
    CursorShape = 32 // negotiated mobile control, host to viewer
};

// Standard shapes only. The viewer owns the low-latency pointer position.
enum class Cursor : std::uint8_t {
    Arrow = 0, Text = 1, Hand = 2, Cross = 3, Move = 4,
    Horizontal = 5, Vertical = 6, NWSE = 7, NESW = 8, Forbidden = 9, Wait = 10
};

enum class Result { NeedMore, Ready, Invalid };
struct Message {
    Type type;
    Bytes payload;
};

// The caller owns the storage. Only Ready advances the span. Consume the
// borrowed payload before compacting or reallocating the receive buffer.
Result take(Bytes &buffer, Message &out);
bool validSize(Type type, std::size_t size);
std::optional<Header> encodeHeader(Type type, std::size_t length);

struct DisplaySize {
    int width = 0;
    int height = 0;
    bool operator==(const DisplaySize &) const = default;
};
// Zero/zero removes the limit. All other dimensions are physical pixels.
std::optional<std::array<std::uint8_t, 4>> encodeDisplayLimit(DisplaySize size);
std::optional<DisplaySize> decodeDisplayLimit(Bytes bytes);

struct Input {
    enum Action : std::uint8_t { Move = 1, Down, Up, Wheel, KeyDown, KeyUp };
    Action action;
    std::uint8_t code; // Button 1/2/3 or Windows virtual key
    std::uint16_t x, y; // Absolute coordinates in [0, 65535]
    std::int16_t value; // Wheel delta or extended-key flag
    constexpr Input(Action action = Move, std::uint8_t code = 0, std::uint16_t x = 0,
                    std::uint16_t y = 0, std::int16_t value = 0)
        : action(action), code(code), x(x), y(y), value(value) {}
    bool operator==(const Input &) const = default;
};

std::array<std::uint8_t, 8> encodeInput(Input in);
std::optional<Input> decodeInput(Bytes bytes);
bool validAudio(Bytes bytes);
bool validText(Bytes bytes);

struct Grant {
    bool control = false;
    bool audio = false;
};
std::uint8_t encodeGrant(Grant grant);
std::optional<Grant> decodeGrant(Bytes bytes);
}
