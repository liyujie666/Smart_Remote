#pragma once
#include <QSslCertificate>
#include <QSslKey>
#include <QTcpServer>
#include <memory>

class RelayServer;
class PunchServer;

// The control channel is separate from the desktop connection. One TLS
// connection represents one authenticated, online device.
class Directory final : public QTcpServer {
public:
    Directory(RelayServer &relay, PunchServer &punch);
    ~Directory() override;
    bool setup(QString dbFile, QSslCertificate cert, QSslKey key, bool requireExisting = false);
    bool registrationOpen = false;
    bool registrationLocalOnly = false;
    int codeLifetimeMs = 300000;
    int retryDelayMs = 60000;
    int updateLoginLifetimeMs = 120000;
    static constexpr qint64 DayMs = 24 * 60 * 60 * 1000;
    qint64 loginLifetimeMs = 7 * DayMs;
private:
    void incomingConnection(qintptr fd) override;
    struct Impl;
    std::unique_ptr<Impl> d;
};
