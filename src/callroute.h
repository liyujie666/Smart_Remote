#pragma once
#include "lan.h"
#include <QJsonObject>
#include <QTcpServer>
#include <QTimer>

class Punch;

// Negotiates one account call. The session cannot use a socket until both
// endpoints have reported the same successful TLS route to the directory.
class CallRoute final : public QTcpServer {
    Q_OBJECT
public:
    CallRoute(QObject *parent, const QList<lan::Endpoint> &interfaces, quint16 port,
              QHostAddress server, quint16 signalPort, QByteArray secret, bool host,
              QHostAddress observed, bool hevc = false);
    void start();
    void message(const QJsonObject &msg);
    void cancel();
    QString stage() const { return m_stage; }
    Punch *punch() const { return m_punch; }
signals:
    void signalPeer(QJsonObject message);
    void stageChanged();
    void established(QSslSocket *socket);
    void failed();
private:
    void incomingConnection(qintptr fd) override;
    bool accepts(const QHostAddress &ip) const;
    void tryNextAddress();
    void attach(QSslSocket *socket);
    void startRelay();
    void relayData();
    void drop();
    void advance();
    void fault();
    void switchTo(const QString &stage);
    QList<lan::Endpoint> m_interfaces;
    QList<QHostAddress> m_candidates;
    QHostAddress m_server, m_observed;
    quint16 m_port, m_signalPort, m_relayPort = 0;
    QByteArray m_secret, m_room, m_ticket;
    bool m_host, m_hevc, m_up = false, m_committed = false, m_advancing = false;
    QString m_stage = "lan";
    QTimer m_deadline;
    QSslSocket *m_socket = nullptr;
    Punch *m_punch = nullptr;
};
