#include "protocol.h"

namespace wire {
namespace {
QByteArray copyBytes(sr::wire::Bytes data)
{
    return {reinterpret_cast<const char *>(data.data()), qsizetype(data.size())};
}
}

QByteArray encodeDisplayLimit(QSize limit)
{
    const auto encoded = sr::wire::encodeDisplayLimit(limit == QSize() ? sr::wire::DisplaySize{}
        : sr::wire::DisplaySize{limit.width(), limit.height()});
    return encoded ? copyBytes(*encoded) : QByteArray{};
}

std::optional<QSize> decodeDisplayLimit(QByteArrayView data)
{
    const auto size = sr::wire::decodeDisplayLimit(bytes(data));
    if (!size) return std::nullopt;
    return size->width ? QSize(size->width, size->height) : QSize{};
}

QByteArray Input::encode() const
{
    return copyBytes(sr::wire::encodeInput(*this));
}

std::optional<Input> Input::decode(QByteArrayView data)
{
    const auto event = sr::wire::decodeInput(bytes(data));
    if (!event) return std::nullopt;
    return Input(*event);
}

QByteArray pack(Type type, QByteArrayView payload)
{
    const auto header = sr::wire::encodeHeader(type, std::size_t(payload.size()));
    if (!header) return {};
    QByteArray packet;
    packet.reserve(HeaderSize + payload.size());
    packet.append(reinterpret_cast<const char *>(header->data()), HeaderSize);
    packet.append(payload);
    return packet;
}

Result take(QByteArray &buffer, Message &out)
{
    auto remaining = bytes(buffer);
    sr::wire::Message msg{};
    const auto result = sr::wire::take(remaining, msg);
    if (result == Result::Ready) {
        // Move an unusually large picture out of the receive buffer instead
        // of keeping its high-water allocation for the rest of the session.
        // The final socket read can also include the next message(s).
        if (msg.payload.size() >= 256 * 1024 && remaining.size() < msg.payload.size()) {
            auto tail = copyBytes(remaining);
            out = {msg.type, std::move(buffer).sliced(HeaderSize, qsizetype(msg.payload.size()))};
            buffer = std::move(tail);
            return result;
        }
        out = {msg.type, copyBytes(msg.payload)};
        buffer.remove(0, buffer.size() - qsizetype(remaining.size()));
    }
    return result;
}
}
