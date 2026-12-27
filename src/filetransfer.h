#pragma once

#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryFile>
#include <QTimer>
#include <QUrl>
#include <functional>
#include <memory>

// One transaction per authenticated session. Only the local user can select
// a source file or a destination folder. Neither path goes on the wire.
class FileTransfer final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(bool inputBlocked READ inputBlocked NOTIFY inputBlockedChanged)
    Q_PROPERTY(QString name READ name NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString destination READ destination NOTIFY changed)
    Q_PROPERTY(qint64 total READ total NOTIFY changed)
    Q_PROPERTY(qint64 completed READ completed NOTIFY changed)
    Q_PROPERTY(quint32 revision READ revision NOTIFY changed)
public:
    using Send = std::function<bool(const QByteArray &)>;
    using Writable = std::function<bool()>;
    static constexpr qint64 MaxBytes = 2LL * 1024 * 1024 * 1024;

    explicit FileTransfer(QObject *parent = nullptr);
    void setTransport(Send send, Writable writable);
    void setActive(bool active);
    bool receive(QByteArrayView packet, bool refuseOffers = false);

    bool active() const { return m_active; }
    bool busy() const { return m_state != Idle; }
    bool pending() const { return m_state == AwaitDecision; }
    bool inputBlocked() const { return m_panelOpen; }
    Q_INVOKABLE bool pickerOpen() const { return m_pickerOpen; }
    QString name() const { return m_name; }
    QString status() const { return m_status; }
    QString destination() const { return m_destination; }
    qint64 total() const { return m_total; }
    qint64 completed() const { return m_completed; }
    quint32 revision() const { return m_revision; }

    Q_INVOKABLE void setPanelOpen(bool open);
    Q_INVOKABLE void setPickerOpen(bool open);
    Q_INVOKABLE bool offer(const QUrl &file);
    Q_INVOKABLE bool accept(const QUrl &directory);
    Q_INVOKABLE void cancel();
signals:
    void changed();
    void inputBlockedChanged();
    void pickerOpened();
    void dismissRequested();
    void incoming();
private:
    enum State { Idle, AwaitAccept, AwaitDecision, Sending, Receiving, AwaitSaved };
    enum Op : quint8 { Offer = 1, Accept, Data, Ack, Digest, Saved, Cancel };
    bool writePacket(Op op, quint64 id, QByteArrayView body = {});
    bool receiveOffer(quint64 id, QByteArrayView body);
    bool error(const QString &message);
    void finish(const QString &message);
    void abortTransfer(const QString &message);
    void pump();

    Send m_send;
    Writable m_writable;
    State m_state = Idle;
    bool m_active = false, m_panelOpen = false, m_pickerOpen = false;
    quint64 m_id = 0, m_retired = 0;
    quint32 m_revision = 0;
    QString m_name, m_status, m_destination;
    qint64 m_total = 0, m_completed = 0, m_sent = 0;
    QFile m_source;
    std::unique_ptr<QTemporaryFile> m_temp;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    QTimer m_pace, m_timeout;
};
