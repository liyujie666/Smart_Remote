#pragma once
#include <QObject>
#include <QHostAddress>
#include <QSslSocket>
#include <memory>

// Only the authenticated signalling service creates short-lived rendezvous
// permits. This socket never forwards desktop traffic.
class PunchServer final : public QObject {
public:
    explicit PunchServer(QObject *parent = nullptr);
    ~PunchServer() override;
    bool bind(QHostAddress address, quint16 port);
    quint16 port() const;
    void allow(QByteArray key);
    void remove(QByteArray key);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// One instance per route attempt. Keep it alive for the whole session.
// The caller must negotiate the normal end-to-end TLS on ready's socket.
class Punch final : public QObject {
    Q_OBJECT
public:
    explicit Punch(QObject *parent = nullptr);
    ~Punch() override;
    void start(QHostAddress server, quint16 port, QByteArray key, bool host);
    // Both sealed payloads start with a nonzero big-endian 64-bit packet ID.
    static constexpr int MaxDatagramPayload = 1152;
    bool sendControl(const QByteArray &bytes);
    bool sendVideo(const QByteArray &bytes);
signals:
    void ready(QSslSocket *socket);
    void controlDatagram(const QByteArray &bytes);
    void videoDatagram(const QByteArray &bytes);
    void failed();
private:
    friend class VideoDatagram;
    bool readyForVideo(bool host) const;
    struct Impl;
    std::unique_ptr<Impl> d;
};
