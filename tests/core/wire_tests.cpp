#include <sr/wire.h>
#include <sr/ima.h>
#include "check.h"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string_view>
#include <vector>

using namespace sr::wire;

namespace {
using Buffer = std::vector<std::uint8_t>;

Buffer unpack(const std::string &hex, std::size_t zeros)
{
    CHECK(!hex.empty() && hex.size() % 2 == 0 && zeros <= MaxVideoBackup);
    Buffer data(hex.size() / 2 + zeros);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        const char *first = hex.data() + i;
        const auto result = std::from_chars(first, first + 2, data[i / 2], 16);
        CHECK(result.ec == std::errc() && result.ptr == first + 2);
    }
    return data;
}

void fields(std::string_view name, Message msg)
{
    const auto b = msg.payload;
    if (msg.type == Type::Input) {
        const auto event = decodeInput(b);
        const auto kind = name.substr(6);
        const bool valid = kind == "move" || kind == "down" || kind == "up" || kind == "wheel"
            || kind == "wheelMin" || kind == "wheelMax" || kind == "keyDown" || kind == "keyUp";
        CHECK(event.has_value() == valid);
        if (event) CHECK(std::ranges::equal(encodeInput(*event), b));
        if (kind == "wheel") CHECK(event->value == -120 && event->x == 258 && event->y == 772);
    } else if (msg.type == Type::DisplayLimit) {
        const auto size = decodeDisplayLimit(b);
        CHECK(size.has_value() == (name != "limit.halfZero" && name != "limit.tooSmall" && name != "limit.tooLarge"));
        if (size) {
            const auto encoded = encodeDisplayLimit(*size);
            CHECK(encoded && std::ranges::equal(*encoded, b));
        }
    } else if (msg.type == Type::Grant) {
        const auto grant = decodeGrant(b);
        CHECK(grant.has_value() == (name != "grant.badBits"));
        if (grant) CHECK(encodeGrant(*grant) == b[0]);
    } else if (msg.type == Type::Audio) {
        CHECK(validAudio(b) == (name == "audio.silence"));
    }
}
}

int main(int argc, char **argv)
try {
    CHECK(argc == 2);
    std::ifstream file(argv[1]);
    CHECK(file);
    std::string line;
    int ready = 0, invalid = 0, partial = 0;
    Buffer stream;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream row(line);
        std::string name, expected, hex;
        std::size_t zeros = 0;
        CHECK(row >> name >> expected >> hex);
        row >> zeros;
        const auto packet = unpack(hex, zeros);
        Bytes bytes(packet);
        Message msg{};
        for (std::size_t i = 0; i < std::min(bytes.size(), std::size_t(HeaderSize)); ++i) {
            auto prefix = bytes.first(i);
            CHECK(take(prefix, msg) == Result::NeedMore && prefix.size() == i);
        }
        const auto result = take(bytes, msg);
        if (expected == "Ready") {
            CHECK(result == Result::Ready && bytes.empty());
            auto prefix = Bytes(packet).first(packet.size() - 1);
            CHECK(take(prefix, msg) == Result::NeedMore && prefix.size() == packet.size() - 1);
            const auto header = encodeHeader(msg.type, msg.payload.size());
            CHECK(header && std::ranges::equal(*header, Bytes(packet).first(HeaderSize)));
            CHECK(std::ranges::equal(msg.payload, Bytes(packet).subspan(HeaderSize)));
            fields(name, msg);
            stream.insert(stream.end(), packet.begin(), packet.end());
            ++ready;
        } else {
            CHECK(bytes.size() == packet.size() && bytes.data() == packet.data());
            if (expected == "NeedMore") {
                CHECK(result == Result::NeedMore);
                ++partial;
            } else {
                CHECK(expected == "Invalid" && result == Result::Invalid);
                if (name.starts_with("size.")) {
                    const auto length = std::stoul(hex.substr(8), nullptr, 16);
                    CHECK(!encodeHeader(Type(packet[3]), length));
                }
                ++invalid;
            }
        }
    }
    CHECK(ready == 56 && partial == 4 && invalid == 37);
    Bytes rest(stream);
    for (int i = 0; i < ready; ++i) {
        Message msg{};
        const auto before = rest.size();
        CHECK(take(rest, msg) == Result::Ready);
        CHECK(rest.size() + msg.payload.size() + HeaderSize == before);
    }
    CHECK(rest.empty());
    CHECK(!decodeGrant({}) && !decodeInput({}) && !decodeDisplayLimit({}) && !validAudio({}));
    CHECK(!encodeDisplayLimit({-1, 0}) && !encodeDisplayLimit({16385, 64}));
    CHECK(!encodeHeader(Type::Frame, std::size_t(-1)));
    CHECK(!encodeHeader(Type::Text, 0) && !encodeHeader(Type::Text, 3));
    CHECK(!encodeHeader(Type::DesktopLock, 0) && !encodeHeader(Type::DesktopLock, 2));
    const auto lockPacket = unpack("535202160000000101", 0);
    const auto lockHeader = encodeHeader(Type::DesktopLock, 1);
    CHECK(lockHeader && std::ranges::equal(*lockHeader, Bytes(lockPacket).first(HeaderSize)));
    auto lockBytes = Bytes(lockPacket);
    Message lockMsg{};
    CHECK(take(lockBytes, lockMsg) == Result::Ready && lockBytes.empty());
    CHECK(lockMsg.type == Type::DesktopLock && lockMsg.payload[0] == 1);
    CHECK(!encodeHeader(Type::ControlKey, 31) && !encodeHeader(Type::ControlKey, 33));
    CHECK(!encodeHeader(Type::ControlFallback, 23) && !encodeHeader(Type::ControlFallback, 1153));
    const auto extension = [](Type type, const char *hex, std::size_t size) {
        const auto packet = unpack(hex, size);
        const auto header = encodeHeader(type, size);
        CHECK(header && std::ranges::equal(*header, Bytes(packet).first(HeaderSize)));
        auto bytes = Bytes(packet);
        Message msg{};
        auto prefix = bytes.first(bytes.size() - 1);
        CHECK(take(prefix, msg) == Result::NeedMore && prefix.size() == bytes.size() - 1);
        CHECK(take(bytes, msg) == Result::Ready && bytes.empty());
        CHECK(msg.type == type && msg.payload.size() == size);
    };
    extension(Type::ControlKey, "5352021700000020", 32);
    extension(Type::ControlFallback, "5352021800000018", 24);
    extension(Type::ControlFallback, "5352021800000480", 1152);
    extension(Type::VideoKey, "5352021900000020", 32);
    extension(Type::VideoIndex, "5352021a0000000c", 12);
    extension(Type::VideoRepair, "5352021b00000008", 8);
    extension(Type::VideoBackup, "5352021c00000009", 9);
    extension(Type::VideoBackup, "5352021c00400008", MaxFrame + 8);
    extension(Type::VideoFallback, "5352021d00000000", 0);
    extension(Type::ClipboardState, "5352021e00000004", 4);
    extension(Type::ClipboardChunk, "5352021f0000000e", 14);
    extension(Type::ClipboardChunk, "5352021f00004000", MaxClipboardChunk);
    extension(Type::CursorShape, "5352022000000001", 1);
    CHECK(!encodeHeader(Type::CursorShape, 0) && !encodeHeader(Type::CursorShape, 2));
    CHECK(!encodeHeader(Type::ClipboardState, 3) && !encodeHeader(Type::ClipboardState, 5));
    CHECK(!encodeHeader(Type::ClipboardChunk, ClipboardHeader));
    CHECK(!encodeHeader(Type::ClipboardChunk, MaxClipboardChunk + 1));
    CHECK(!encodeHeader(Type::VideoFallback, 1));
    CHECK(!isHevcFrame({}) && !isHevcFrame(unpack("484556", 0)));
    CHECK(!isHevcFrame(unpack("0000000167", 0)) && !isHevcFrame(unpack("ffd8ffd9", 0)));
    CHECK(isHevcFrame(unpack("48455643000000014001", 0)));
    CHECK(!encodeHeader(Type::VideoKey, 31) && !encodeHeader(Type::VideoKey, 33));
    CHECK(!encodeHeader(Type::VideoIndex, 11) && !encodeHeader(Type::VideoIndex, 13));
    CHECK(!encodeHeader(Type::VideoRepair, 7) && !encodeHeader(Type::VideoRepair, 9));
    CHECK(!encodeHeader(Type::VideoBackup, 8) && !encodeHeader(Type::VideoBackup, MaxFrame + 9));
    CHECK(!encodeHeader(Type::VideoBackup, std::size_t(-1)) && !encodeHeader(Type::Frame, MaxFrame + 1));
    for (const auto hex : {"5352021c00000008", "5352021c00400009", "5352021d00000008"}) {
        const auto packet = unpack(hex, 0);
        Bytes bytes(packet);
        Message msg{};
        CHECK(take(bytes, msg) == Result::Invalid && bytes.size() == HeaderSize);
    }
    CHECK(!encodeHeader(Type::Text, MaxTextBytes + 2));
    CHECK(validText(unpack("00614f60d83dde00", 0)));
    CHECK(validText(Buffer(MaxTextBytes, 0x41)));
    for (const auto bad : {"00", "000d", "007f", "2028", "dc00", "d800", "d8000020", "d800d800"})
        CHECK(!validText(unpack(bad, 0)));
    sr::ima::Pcm pcm;
    Buffer audio(AudioBytes, 0);
    CHECK(sr::ima::decode(audio, pcm));
    CHECK(std::all_of(pcm.begin(), pcm.end(), [](auto s) { return s == 0; }));
    audio[0] = 0xfe; audio[1] = 0xff;
    audio[3] = 0x34; audio[4] = 0x12;
    audio[6] = 0xf7;
    CHECK(sr::ima::decode(audio, pcm));
    CHECK(pcm[0] == -2 && pcm[1] == 0x1234 && pcm[2] == 9 && pcm[3] == 0x1234 - 11);
    audio[2] = audio[5] = 88;
    CHECK(sr::ima::decode(audio, pcm) && pcm[2] == 32767 && pcm[3] == -32768);
    audio[5] = 89;
    CHECK(!sr::ima::decode(audio, pcm) && !sr::ima::decode({}, pcm));
    std::cout << "SR/2: " << ready << " ready, " << partial << " partial, " << invalid << " invalid\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
