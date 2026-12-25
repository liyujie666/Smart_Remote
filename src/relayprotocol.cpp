#include "relayprotocol.h"
#include <QHostAddress>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QRegularExpression>

namespace relay {
std::optional<Address> parse(const QString &address)
{
    const auto parts = address.trimmed().toLower().split(':');
    const auto &host = parts.first();
    if (parts.size() > 2 || host.size() > 253 || host.isEmpty()) return {};
    static const QRegularExpression label("^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?$");
    for (const auto &s : host.split('.'))
        if (!label.match(s).hasMatch()) return {};
    const QHostAddress ip(host);
    if (!ip.isNull() && (host != ip.toString() || ip == QHostAddress::AnyIPv4
            || ip == QHostAddress::Broadcast || ip.isMulticast())) return {};
    if (ip.isNull() && !host.contains(QRegularExpression("[a-z]"))) return {};
    const int port = parts.size() == 1 ? Port : parts.last().toInt();
    if (port < 1 || port > 65535 || (parts.size() == 2 && QString::number(port) != parts.last()))
        return {};
    return Address{host, quint16(port)};
}

QByteArray nonce()
{
    quint32 bytes[NonceBytes / 4];
    QRandomGenerator::system()->fillRange(bytes);
    return QByteArray(reinterpret_cast<const char *>(bytes), NonceBytes);
}

QByteArray room(const QByteArray &invitation)
{
    return QMessageAuthenticationCode::hash("SmartRemote/2/relay-room", invitation,
                                            QCryptographicHash::Sha256);
}

// v0.8.0/1 hosts already exchange a fresh, private registration key with
// the pinned directory for a single update. The viewer only knows the room.
// Never send the registration key itself as an account credential.
QByteArray legacyUpdateLogin(const QByteArray &room, const QByteArray &registrationKey)
{
    if (room.size() != RoomBytes || registrationKey.size() != NonceBytes) return {};
    return QMessageAuthenticationCode::hash("SmartRemote/update-login/1/" + room,
                                            registrationKey, QCryptographicHash::Sha256);
}

// Only a host can allocate a room. The relay access key and the desktop
// invitation are independent. Neither is included in the routing preface.
QByteArray request(const QByteArray &challenge, const QByteArray &room, const QByteArray &adminKey)
{
    const QByteArray header = (adminKey.isEmpty() ? "SR2/V" : "SR2/H") + room;
    return header + (adminKey.isEmpty() ? QByteArray(32, 0) :
        QMessageAuthenticationCode::hash(challenge + header, adminKey, QCryptographicHash::Sha256));
}

bool validRegistration(const QByteArray &data, const QByteArray &challenge, const QByteArray &adminKey)
{
    if (data.size() != RequestBytes || !data.startsWith("SR2/H") || adminKey.size() != 32)
        return false;
    const auto expected = request(challenge, data.mid(5, RoomBytes), adminKey);
    quint32 diff = 0;
    for (int i = RequestBytes - 32; i < RequestBytes; ++i)
        diff |= quint8(data[i]) ^ quint8(expected[i]);
    return diff == 0;
}
}
