#pragma once

#include "nativeinput.h"
#include "audio.h"
#include <QElapsedTimer>
#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QThread>
#include <QTimer>
#include <QWinEventNotifier>

class Session;
class DesktopView;
class QQuickWindow;
class MediaWorker;

class Bridge final : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    using Grab = std::function<QImage(QString &, bool includePointer, bool refresh)>;
    Bridge(Session &session, DesktopView &view, QQuickWindow &window);
    Bridge(Session &session, DesktopView &view, QQuickWindow &window, Grab grab, NativeInput::Send send);
    ~Bridge() override;
    bool nativeEventFilter(const QByteArray &type, void *message, qintptr *result) override;
private:
    void changed();
    void capture();
    void scheduleCapture();
    void decode(const QByteArray &packet);
    Session &m_session;
    DesktopView &m_view;
    QQuickWindow &m_window;
    NativeInput m_input;
    AudioEngine m_audio;
    QTimer m_schedule;
    QWinEventNotifier m_precision;
    QElapsedTimer m_clock;
    qint64 m_deadline = 0;
    QThread m_thread;
    MediaWorker *m_worker;
    quint64 m_generation = 0;
    bool m_busy = false;
    bool m_waitingForSlot = false;
    bool m_hotkey = false;
    bool m_watchLock = false;
};
