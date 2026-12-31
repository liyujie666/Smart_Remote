#include <sr/wire.h>
#include <algorithm>

namespace sr::wire {
namespace {
using Byte = std::uint8_t;

std::uint16_t read16(Bytes b, std::size_t pos)
{
    return std::uint16_t((b[pos] << 8) | b[pos + 1]);
}

void write16(Byte *out, std::uint16_t value)
{
    out[0] = Byte(value >> 8);
    out[1] = Byte(value);
}

bool validDisplay(DisplaySize size)
{
    return size == DisplaySize{} || (size.width >= 64 && size.height >= 64
        && size.width <= 16384 && size.height <= 16384);
}
}

bool isHevcFrame(Bytes frame)
{
    return frame.size() >= HevcPrefix.size()
        && std::equal(HevcPrefix.begin(), HevcPrefix.end(), frame.begin());
}

bool validSize(Type type, std::size_t size)
{
    switch (type) {
    case Type::Frame: return size > 0 && size <= MaxFrame;
    case Type::Grant:
    case Type::CursorShape:
    case Type::DesktopLock: return size == 1;
    case Type::ControlKey:
    case Type::VideoKey: return size == 32;
    case Type::ControlFallback: return size >= 24 && size <= 1152;
    case Type::VideoIndex: return size == 12;
    case Type::VideoRepair: return size == 8;
    case Type::VideoBackup: return size > 8 && size <= MaxVideoBackup;
    case Type::ClipboardState: return size == 4;
    case Type::ClipboardChunk: return size > ClipboardHeader && size <= MaxClipboardChunk;
    case Type::HostVersion: return size >= 6 && size <= 18; // availability + numeric version
    case Type::RequestUpdate: return size >= 5 && size <= 17;
    case Type::UpdateStatus: return size == 2;
    case Type::Restart: return size == 24; // fresh single-use PSK, inside the existing TLS session
    case Type::RestartAck:
        return size == 0;
    case Type::DisplayLimit:
    case Type::DesktopMode: return size == 4;
    case Type::DesktopResult: return size == 9; // requested + actual dimensions + success
    case Type::Audio: return size == AudioBytes;
    case Type::File: return size >= 9 && size <= MaxFile;
    case Type::Input: return size == 8;
    case Type::Text: return size && size <= MaxTextBytes && size % 2 == 0;
    case Type::Deny:
    case Type::VideoFallback:
    case Type::FrameAck:
    case Type::Release:
    case Type::Ping:
    case Type::Pong:
    case Type::AudioStopped:
    case Type::InputBlocked: return size == 0;
    }
    return false;
}

std::optional<Header> encodeHeader(Type type, std::size_t length)
{
    if (!validSize(type, length)) return std::nullopt;
    return Header{'S', 'R', 2, Byte(type), Byte(length >> 24), Byte(length >> 16),
                  Byte(length >> 8), Byte(length)};
}

Result take(Bytes &buffer, Message &out)
{
    if (buffer.size() < HeaderSize) return Result::NeedMore;
    if (buffer[0] != 'S' || buffer[1] != 'R' || buffer[2] != 2) return Result::Invalid;
    const auto type = Type(buffer[3]);
    const auto size = (std::uint32_t(read16(buffer, 4)) << 16) | read16(buffer, 6);
    if (!validSize(type, size)) return Result::Invalid;
    if (buffer.size() < HeaderSize + size) return Result::NeedMore;
    out = {type, buffer.subspan(HeaderSize, size)};
    buffer = buffer.subspan(HeaderSize + size);
    return Result::Ready;
}

std::optional<std::array<Byte, 4>> encodeDisplayLimit(DisplaySize size)
{
    if (!validDisplay(size)) return std::nullopt;
    std::array<Byte, 4> bytes;
    write16(bytes.data(), std::uint16_t(size.width));
    write16(bytes.data() + 2, std::uint16_t(size.height));
    return bytes;
}

std::optional<DisplaySize> decodeDisplayLimit(Bytes bytes)
{
    if (bytes.size() != 4) return std::nullopt;
    const DisplaySize size{read16(bytes, 0), read16(bytes, 2)};
    if (!validDisplay(size)) return std::nullopt;
    return size;
}

std::array<Byte, 8> encodeInput(Input in)
{
    std::array<Byte, 8> bytes{Byte(in.action), in.code};
    write16(bytes.data() + 2, in.x);
    write16(bytes.data() + 4, in.y);
    write16(bytes.data() + 6, std::uint16_t(in.value));
    return bytes;
}

std::optional<Input> decodeInput(Bytes b)
{
    if (b.size() != 8) return std::nullopt;
    using enum Input::Action;
    const Input in{Input::Action(b[0]), b[1], read16(b, 2), read16(b, 4), std::int16_t(read16(b, 6))};
    switch (in.action) {
    case Move:
        if (in.code || in.value) return std::nullopt;
        break;
    case Down: case Up:
        if (in.code < 1 || in.code > 3 || in.value) return std::nullopt;
        break;
    case Wheel:
        if (in.code || !in.value || in.value < -2400 || in.value > 2400)
            return std::nullopt;
        break;
    case KeyDown: case KeyUp:
        if (in.code < 8 || in.code > 254 || in.x || in.y || (in.value != 0 && in.value != 1))
            return std::nullopt;
        break;
    default: return std::nullopt;
    }
    return in;
}

// A single committed line. Editing keys (including Enter) have a separate
// path and must never be synthesized by submitting a draft.
bool validText(Bytes bytes)
{
    if (!validSize(Type::Text, bytes.size())) return false;
    bool lowExpected = false;
    for (std::size_t i = 0; i < bytes.size(); i += 2) {
        const auto ch = read16(bytes, i);
        if (ch < 0x20 || (ch >= 0x7f && ch < 0xa0) || ch == 0x2028 || ch == 0x2029)
            return false;
        if (lowExpected != (ch >= 0xdc00 && ch <= 0xdfff)) return false;
        lowExpected = ch >= 0xd800 && ch <= 0xdbff;
    }
    return !lowExpected;
}

bool validAudio(Bytes bytes)
{
    return bytes.size() == AudioBytes && bytes[2] <= MaxAudioIndex && bytes[5] <= MaxAudioIndex;
}

std::uint8_t encodeGrant(Grant grant)
{
    return Byte((grant.control ? 1 : 0) | (grant.audio ? 2 : 0));
}

std::optional<Grant> decodeGrant(Bytes bytes)
{
    if (bytes.size() != 1 || bytes[0] > 3) return std::nullopt;
    return Grant{bool(bytes[0] & 1), bool(bytes[0] & 2)};
}
}
