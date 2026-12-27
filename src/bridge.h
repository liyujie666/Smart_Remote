#pragma once

#include "nativeinput.h"
#include "displaymode.h"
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
    Bridge(Session &session, DesktopView &view, QQuickWindow &window, Grab grab, NativeInput::Send send,
           std::unique_ptr<DisplayMode> display = {});
    ~Bridge() override;
    bool nativeEventFilter(const QByteArray &type, void *message, qintptr *result) override;
private:
    void changed();
    void refreshDesktopAccess();
    bool inputReady();
    QTimer m_desktopCheck;
    bool m_detached = false, m_suspended = false;
    bool m_lockNotified = false;
    unsigned long m_sessionId = 0;
    void watchLocalMouse(bool enable);
    void switchDesktop(QSize pixels, int retries = 3);
    void restoreDesktop(int attempts);
    void capture();
    void scheduleCapture();
    void decode(const QByteArray &packet);
    Session &m_session;
    DesktopView &m_view;
    QQuickWindow &m_window;
    NativeInput m_input;
    std::unique_ptr<DisplayMode> m_display;
    AudioEngine m_audio;
    QTimer m_schedule;
    QWinEventNotifier m_precision;
    QElapsedTimer m_clock;
    qint64 m_deadline = 0;
    QThread m_thread;
    MediaWorker *m_worker;
    quint64 m_generation = 0;
    quint64 m_viewRevision = 0;
    quint64 m_modeRevision = 0;
    bool m_switching = false;
    int m_resumeAfterAcks = 0;
    qint64 m_captureGraceUntil = 0;
    bool m_busy = false;
    bool m_waitingForSlot = false;
    bool m_hotkey = false;
    bool m_watchLock = false;
    bool m_watchMouse = false;
};
