#include "protocol.h"
#include "audio.h"
#include <QtEndian>

namespace wire {
namespace {
bool validTextSize(qsizetype size)
{
    return size > 0 && size <= MaxTextBytes && size % 2 == 0;
}

bool validSize(Type type, quint32 size)
{
    switch (type) {
    case Type::Frame: return size > 0 && size <= MaxJpeg;
    case Type::Grant: return size == 1;
    case Type::HostVersion: return size >= 6 && size <= 18; // availability + numeric version
    case Type::RequestUpdate: return size >= 5 && size <= 17;
    case Type::UpdateStatus: return size == 2;
    case Type::Restart: return size == 24; // fresh single-use PSK, inside the existing TLS session
    case Type::RestartAck:
        return size == 0;
    case Type::DisplayLimit:
    case Type::DesktopMode: return size == 4;
    case Type::DesktopResult: return size == 9; // requested + actual dimensions + success
    case Type::Audio: return size == audio::PacketBytes;
    case Type::File: return size >= 9 && size <= 16393;
    case Type::Input: return size == 8;
    case Type::Text: return validTextSize(size);
    case Type::Deny:
    case Type::FrameAck:
    case Type::Release:
    case Type::Ping:
    case Type::Pong:
    case Type::AudioStopped:
    case Type::InputBlocked: return size == 0;
    }
    return false;
}

bool validDisplay(QSize size)
{
    return size.width() >= 64 && size.height() >= 64
        && size.width() <= 16384 && size.height() <= 16384;
}
}

std::optional<QString> decodeText(QByteArrayView bytes)
{
    if (!validTextSize(bytes.size())) return std::nullopt;
    QString text(bytes.size() / 2, Qt::Uninitialized);
    qFromBigEndian<quint16>(bytes.data(), text.size(), text.data());
    if (!text.isValidUtf16()) return std::nullopt;
    // Editing keys, including Enter, travel separately from a committed line.
    for (const auto ch : text) {
        const auto u = ch.unicode();
        if (u < 0x20 || (u >= 0x7f && u < 0xa0) || u == 0x2028 || u == 0x2029)
            return std::nullopt;
    }
    return text;
}

QByteArray encodeDisplayLimit(QSize limit)
{
    if (limit == QSize() || limit.isNull()) return QByteArray(4, '\0');
    if (!validDisplay(limit)) return {};
    QByteArray bytes(4, Qt::Uninitialized);
    qToBigEndian(quint16(limit.width()), bytes.data());
    qToBigEndian(quint16(limit.height()), bytes.data() + 2);
    return bytes;
}

std::optional<QSize> decodeDisplayLimit(QByteArrayView bytes)
{
    if (bytes.size() != 4) return std::nullopt;
    const QSize size(qFromBigEndian<quint16>(bytes.data()), qFromBigEndian<quint16>(bytes.data() + 2));
    if (size.isNull()) return QSize();
    if (!validDisplay(size)) return std::nullopt;
    return size;
}

QByteArray Input::encode() const
{
    QByteArray bytes(8, Qt::Uninitialized);
    bytes[0] = char(action);
    bytes[1] = char(code);
    qToBigEndian(x, bytes.data() + 2);
    qToBigEndian(y, bytes.data() + 4);
    qToBigEndian(value, bytes.data() + 6);
    return bytes;
}

std::optional<Input> Input::decode(QByteArrayView b)
{
    if (b.size() != 8)
        return std::nullopt;
    Input in{Action(quint8(b[0])), quint8(b[1]), qFromBigEndian<quint16>(b.data()+2),
             qFromBigEndian<quint16>(b.data()+4), qFromBigEndian<qint16>(b.data()+6)};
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

QByteArray pack(Type type, QByteArrayView payload)
{
    if (payload.size() > MaxJpeg || !validSize(type, quint32(payload.size())))
        return {};
    QByteArray bytes(HeaderSize, Qt::Uninitialized);
    bytes[0] = 'S';
    bytes[1] = 'R';
    bytes[2] = 2;
    bytes[3] = char(type);
    qToBigEndian(quint32(payload.size()), bytes.data() + 4);
    bytes.append(payload.data(), payload.size());
    return bytes;
}

Result take(QByteArray &buffer, Message &out)
{
    if (buffer.size() < HeaderSize)
        return Result::NeedMore;
    if (buffer[0] != 'S' || buffer[1] != 'R' || buffer[2] != 2)
        return Result::Invalid;
    const auto type = Type(quint8(buffer[3]));
    const auto size = qFromBigEndian<quint32>(buffer.constData() + 4);
    if (!validSize(type, size))
        return Result::Invalid;
    if (buffer.size() < HeaderSize + size)
        return Result::NeedMore;
    out = {type, buffer.mid(HeaderSize, size)};
    buffer.remove(0, HeaderSize + size);
    return Result::Ready;
}
}
