#include "lan.h"
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QSslCipher>
#include <QSslConfiguration>
#include <QSslPreSharedKeyAuthenticator>
#include <algorithm>

namespace lan {
namespace {
constexpr char Alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
static_assert(sizeof(Alphabet) == 33);
constexpr int CodeLength = 24;
const QByteArray Identity("SmartRemote/2");
const QByteArray DisplayProtocol("smartremote-display/1");
const QByteArray TextProtocol("smartremote-text/1");
const QByteArray MobileLockProtocol("smartremote-text/2");
const QByteArray DesktopLockProtocol("smartremote-update/2");
const QByteArray ControlProtocol("smartremote-control/1");
const QByteArray VideoProtocol("smartremote-video/1");
// Offer the matching legacy protocol immediately after each new one.
// HEVC must not grant desktop-only capabilities to a mobile controller.
const QByteArray MobileHevc("smartremote-text/3");
const QByteArray MobileCursor("smartremote-text/4");
const QByteArray MobileCursorHevc("smartremote-text/5");
const QByteArray DesktopHevc("smartremote-update/3");
const QByteArray ControlHevc("smartremote-control/2");
const QByteArray VideoHevc("smartremote-video/2");
// Clipboard is independent of the codec and transport. Each new desktop
// protocol has an AVC and HEVC variant; retain the old offers below both.
const QByteArray DesktopClipboard("smartremote-update/4");
const QByteArray DesktopClipboardHevc("smartremote-update/5");
const QByteArray ControlClipboard("smartremote-control/3");
const QByteArray ControlClipboardHevc("smartremote-control/4");
const QByteArray VideoClipboard("smartremote-video/3");
const QByteArray VideoClipboardHevc("smartremote-video/4");
const QByteArray DesktopProtocol("smartremote-display/2");
const QByteArray UpdateProtocol("smartremote-update/1");
const QString Suite = QStringLiteral("ECDHE-PSK-CHACHA20-POLY1305");

bool isPrivateV4(const QHostAddress &a)
{
    if (a.protocol() != QAbstractSocket::IPv4Protocol)
        return false;
    const auto ip = a.toIPv4Address();
    return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8
        || (ip >> 16) == 0xa9fe;
}
}

bool Endpoint::accepts(const QHostAddress &peer) const
{
    if (prefix < 1 || prefix > 32 || !peer.isInSubnet(address, prefix))
        return false;
    // Loopback endpoints are constructed only by the in-process integration tests.
    if (address.isLoopback())
        return peer.isLoopback();
    return isPrivateV4(address) && isPrivateV4(peer) && peer != address;
}

QList<Endpoint> interfaces()
{
    QList<Endpoint> result;
    for (const auto &nic : QNetworkInterface::allInterfaces()) {
        const auto flags = nic.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning)
            || (flags & QNetworkInterface::IsLoopBack))
            continue;
        for (const auto &entry : nic.addressEntries()) {
            if (isPrivateV4(entry.ip()) && entry.prefixLength() > 0)
                result.append({entry.ip(), entry.prefixLength()});
        }
    }
    std::stable_sort(result.begin(), result.end(), [](const Endpoint &a, const Endpoint &b) {
        return !a.address.isLinkLocal() && b.address.isLinkLocal();
    });
    return result;
}

QString newCode()
{
    QString code;
    for (int i = 0; i < CodeLength; ++i) {
        if (i && i % 4 == 0) code += '-';
        code += QLatin1Char(Alphabet[QRandomGenerator::system()->bounded(32)]);
    }
    return code;
}

QByteArray normalizeCode(const QString &text)
{
    if (text.size() > 64) return {};
    QByteArray key = text.trimmed().remove('-').remove(' ').toUpper().toLatin1();
    if (key.size() != CodeLength) return {};
    for (const char c : key)
        if (!QByteArrayView(Alphabet).contains(c)) return {};
    return key;
}

bool initTls()
{
    if (QSslSocket::activeBackend() != "openssl" && !QSslSocket::setActiveBackend("openssl"))
        return false;
    return QSslSocket::supportsSsl() && !QSslCipher(Suite).isNull();
}

bool configure(QSslSocket *socket, const QByteArray &key, bool server, bool controlChannel, bool videoChannel,
               bool hevc)
{
    const QSslCipher cipher(Suite);
    if ((key.size() != CodeLength && key.size() != 32) || cipher.isNull() || QSslSocket::activeBackend() != "openssl")
        return false;
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->setReadBufferSize(256 * 1024);
    auto config = QSslConfiguration::defaultConfiguration();
    // This is a PSK-only handshake. No X.509 certificates or anonymous fallback.
    config.setProtocol(QSsl::TlsV1_2);
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    config.setCiphers(QList<QSslCipher>{cipher});
    // Legacy peers reject unknown message types. Only use display requests
    // if both endpoints explicitly negotiated the extension during TLS.
    // Mobile text includes video limits only, never mode switches or updates.
    QList<QByteArray> protocols{DesktopLockProtocol, UpdateProtocol, DesktopProtocol, DisplayProtocol};
    if (hevc) protocols.prepend(DesktopHevc);
    protocols.prepend(DesktopClipboard);
    if (hevc) protocols.prepend(DesktopClipboardHevc);
    if (controlChannel) {
        // The desktop P2P video extension also includes the control channel.
        // Keep its predecessor in the offer for control-only peers.
        protocols.prepend(ControlProtocol);
        if (hevc) protocols.prepend(ControlHevc);
        protocols.prepend(ControlClipboard);
        if (hevc) protocols.prepend(ControlClipboardHevc);
        if (videoChannel && qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_CHANNEL") != 1) {
            protocols.prepend(VideoProtocol);
            if (hevc) protocols.prepend(VideoHevc);
            protocols.prepend(VideoClipboard);
            if (hevc) protocols.prepend(VideoClipboardHevc);
        }
    }
    if (server) {
        protocols.prepend(TextProtocol);
        protocols.prepend(MobileLockProtocol);
        if (hevc) protocols.prepend(MobileHevc);
        protocols.prepend(MobileCursor);
        if (hevc) protocols.prepend(MobileCursorHevc);
    }
    config.setAllowedNextProtocols(protocols);
    config.setSslOption(QSsl::SslOptionDisableSessionTickets, true);
    config.setSslOption(QSsl::SslOptionDisableSessionSharing, true);
    config.setSslOption(QSsl::SslOptionDisableSessionPersistence, true);
    if (server) config.setPreSharedKeyIdentityHint(Identity);
    socket->setSslConfiguration(config);
    QObject::connect(socket, &QSslSocket::preSharedKeyAuthenticationRequired, socket,
        [key, server](QSslPreSharedKeyAuthenticator *auth) {
            if (server) {
                if (auth->identity() != Identity) return;
            } else {
                if (auth->identityHint() != Identity) return;
                auth->setIdentity(Identity);
            }
            auth->setPreSharedKey(key);
        });
    return true;
}

bool verified(const QSslSocket &socket)
{
    return socket.isEncrypted() && socket.sessionProtocol() == QSsl::TlsV1_2
        && socket.sessionCipher().name() == Suite;
}

bool supportsClipboard(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == DesktopClipboard || protocol == DesktopClipboardHevc
        || protocol == ControlClipboard || protocol == ControlClipboardHevc
        || protocol == VideoClipboard || protocol == VideoClipboardHevc;
}

bool supportsHevc(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == MobileHevc || protocol == MobileCursorHevc
        || protocol == DesktopHevc || protocol == ControlHevc || protocol == VideoHevc
        || protocol == DesktopClipboardHevc || protocol == ControlClipboardHevc || protocol == VideoClipboardHevc;
}

bool supportsVideoChannel(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == VideoProtocol || protocol == VideoHevc || protocol == VideoClipboard || protocol == VideoClipboardHevc;
}

bool supportsControlChannel(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == ControlProtocol || protocol == ControlHevc || protocol == ControlClipboard
        || protocol == ControlClipboardHevc || supportsVideoChannel(socket);
}

bool supportsDisplayLimit(const QSslSocket &socket)
{
    return socket.sslConfiguration().nextNegotiatedProtocol() == DisplayProtocol
        || supportsText(socket) || supportsDesktopMode(socket);
}

bool supportsText(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == TextProtocol || protocol == MobileLockProtocol || protocol == MobileHevc
        || supportsCursorShape(socket);
}

bool supportsCursorShape(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == MobileCursor || protocol == MobileCursorHevc;
}

bool supportsDesktopLock(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == MobileLockProtocol || protocol == MobileHevc || supportsCursorShape(socket)
        || protocol == DesktopLockProtocol
        || protocol == DesktopHevc || supportsClipboard(socket) || supportsControlChannel(socket);
}

bool supportsDesktopMode(const QSslSocket &socket)
{
    return socket.sslConfiguration().nextNegotiatedProtocol() == DesktopProtocol || supportsPeerUpdate(socket);
}

bool supportsPeerUpdate(const QSslSocket &socket)
{
    const auto protocol = socket.sslConfiguration().nextNegotiatedProtocol();
    return protocol == UpdateProtocol || protocol == DesktopLockProtocol || protocol == DesktopHevc
        || supportsClipboard(socket) || supportsControlChannel(socket);
}
}
