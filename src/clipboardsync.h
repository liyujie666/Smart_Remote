#pragma once

#include "protocol.h"
#include <QImage>
#include <QTimer>
#include <functional>

// Scoped to a single authenticated desktop control session. Each side
// advertises a fresh receive epoch after a lock, pause or permission change.
class ClipboardSync final : public QObject {
    Q_OBJECT
public:
    using Send = std::function<bool(wire::Type, QByteArrayView)>;
    using Writable = std::function<bool()>;
    ClipboardSync();
    void setTransport(Send send, Writable writable);
    void configure(bool negotiated, bool enabled);
    bool receive(wire::Type type, QByteArrayView packet);
    bool active() const { return m_local && m_peer; }
    static void copyPrivate(const QString &text);
signals:
    void activeChanged();
    void warning(const QString &message);
private:
    void reset();
    void changeEpochs(quint32 local, quint32 peer);
    void readLocal();
    void processImage(QImage pixels, QByteArray png);
    void transmit(quint8 format, QByteArray data);
    void pump();

    Send m_send;
    Writable m_writable;
    quint32 m_local = 0, m_peer = 0;
    QMetaObject::Connection m_changes;
    QTimer m_read, m_pace, m_expire;
    quint8 m_inFormat = 0, m_outFormat = 0;
    quint32 m_total = 0, m_offset = 0;
    QByteArray m_in, m_out;
    quint64 m_revision = 0;
    bool m_processing = false;
    std::function<void()> m_nextImage;
};
