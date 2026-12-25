#pragma once

#include <QByteArray>
#include <QString>
#include <optional>

namespace relay {
constexpr int NonceBytes = 32;
constexpr int RoomBytes = 32;
constexpr int RequestBytes = 5 + RoomBytes + 32;
constexpr quint16 Port = 45874;
struct Address {
    QString host;
    quint16 port;
    QString display() const { return host + ':' + QString::number(port); }
};
std::optional<Address> parse(const QString &address);
QByteArray nonce();
QByteArray room(const QByteArray &invitation);
QByteArray legacyUpdateLogin(const QByteArray &room, const QByteArray &registrationKey);
QByteArray request(const QByteArray &challenge, const QByteArray &room, const QByteArray &adminKey);
bool validRegistration(const QByteArray &request, const QByteArray &challenge, const QByteArray &adminKey);
}
