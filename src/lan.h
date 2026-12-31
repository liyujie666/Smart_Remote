#pragma once

#include <QHostAddress>
#include <QSslSocket>

namespace lan {
struct Endpoint {
    QHostAddress address;
    int prefix = -1;
    bool accepts(const QHostAddress &peer) const;
};
QList<Endpoint> interfaces();
QString newCode();
QByteArray normalizeCode(const QString &text);
bool initTls();
bool configure(QSslSocket *socket, const QByteArray &key, bool server,
               bool controlChannel = false, bool videoChannel = true, bool hevc = false);
bool verified(const QSslSocket &socket);
bool supportsClipboard(const QSslSocket &socket);
bool supportsHevc(const QSslSocket &socket);
bool supportsVideoChannel(const QSslSocket &socket);
bool supportsControlChannel(const QSslSocket &socket);
bool supportsDisplayLimit(const QSslSocket &socket);
bool supportsText(const QSslSocket &socket);
bool supportsCursorShape(const QSslSocket &socket);
bool supportsDesktopLock(const QSslSocket &socket);
bool supportsDesktopMode(const QSslSocket &socket);
bool supportsPeerUpdate(const QSslSocket &socket);
}
