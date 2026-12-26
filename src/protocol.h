#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QSize>
#include <sr/wire.h>

namespace wire {
using sr::wire::Port;
using sr::wire::HeaderSize;
using sr::wire::Type;
using sr::wire::Result;
constexpr int MaxJpeg = sr::wire::MaxFrame;

inline sr::wire::Bytes bytes(QByteArrayView data)
{
    return {reinterpret_cast<const std::uint8_t *>(data.data()), std::size_t(data.size())};
}

// Two physical pixel dimensions. A zero pair removes the viewer's limit.
QByteArray encodeDisplayLimit(QSize limit);
std::optional<QSize> decodeDisplayLimit(QByteArrayView bytes);

struct Input : sr::wire::Input {
    using sr::wire::Input::Input;
    explicit Input(const sr::wire::Input &event) : sr::wire::Input(event) {}
    QByteArray encode() const;
    static std::optional<Input> decode(QByteArrayView bytes);
    bool operator==(const Input &) const = default;
};

struct Message {
    Type type;
    QByteArray payload;
};

QByteArray pack(Type type, QByteArrayView payload = {});
Result take(QByteArray &buffer, Message &out);
}

Q_DECLARE_METATYPE(wire::Input)
