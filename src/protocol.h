#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QSize>
#include <QString>
#include <optional>

namespace wire {
constexpr quint16 Port = 45873;
constexpr int MaxJpeg = 4 * 1024 * 1024;
constexpr int HeaderSize = 8;
constexpr int MaxTextBytes = 2048; // 1024 UTF-16 code units, big endian

enum class Type : quint8 {
    Grant = 1, Deny, Frame, FrameAck, Input, Release, Ping, Pong, InputBlocked,
    Audio, File, AudioStopped, DisplayLimit, DesktopMode, DesktopResult,
    HostVersion, RequestUpdate, UpdateStatus, Restart, RestartAck, Text
};

std::optional<QString> decodeText(QByteArrayView bytes);

// Two physical pixel dimensions. A zero pair removes the viewer's limit.
QByteArray encodeDisplayLimit(QSize limit);
std::optional<QSize> decodeDisplayLimit(QByteArrayView bytes);

// Coordinates use the Windows absolute [0, 65535] range, independent of DPI.
struct Input {
    enum Action : quint8 { Move = 1, Down, Up, Wheel, KeyDown, KeyUp };
    Action action = Move;
    quint8 code = 0; // Button 1/2/3 or Windows virtual key
    quint16 x = 0;
    quint16 y = 0;
    qint16 value = 0; // Vertical wheel delta or extended-key flag
    QByteArray encode() const;
    static std::optional<Input> decode(QByteArrayView bytes);
    bool operator==(const Input &) const = default;
};

struct Message {
    Type type;
    QByteArray payload;
};

QByteArray pack(Type type, QByteArrayView payload = {});
enum class Result { NeedMore, Ready, Invalid };
Result take(QByteArray &buffer, Message &out);
}

Q_DECLARE_METATYPE(wire::Input)
