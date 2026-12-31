#pragma once

#include "nativeinput.h"
#include "displaymode.h"
#include "audio.h"
#include "console/desktop_agent.h"
#include <QElapsedTimer>
#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QThread>
#include <QTimer>
#include <QWinEventNotifier>
#include <optional>

class Session;
class DesktopView;
class QQuickWindow;
class MediaWorker;

class Bridge final : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    using Grab = std::function<QImage(QString &, bool includePointer, bool refresh)>;
    using CursorHandle = std::function<quintptr()>;
    Bridge(Session &session, DesktopView &view, QQuickWindow &window);
    Bridge(Session &session, DesktopView &view, QQuickWindow &window, Grab grab, NativeInput::Send send,
           std::unique_ptr<DisplayMode> display = {}, CursorHandle cursor = {});
    ~Bridge() override;
    bool nativeEventFilter(const QByteArray &type, void *message, qintptr *result) override;
private:
    void changed();
    void updateWindowCache();
    void trimIdleGraphics();
    QMetaObject::Connection m_trimConnection;
    void refreshDesktopAccess();
    bool inputReady();
    QTimer m_desktopCheck;
    QTimer m_idleTray;
    bool m_detached = false, m_suspended = false;
    bool m_lockNotified = false;
    bool m_physical = false;
    sr::console::Binding m_binding;
    bool m_confirmedLock = false; // Selects the notice only, never an input grant.
    unsigned long m_sessionId = 0;
    void watchLocalMouse(bool enable);
    void switchDesktop(QSize pixels, int retries = 3);
    void restoreDesktop(int attempts);
    void capture();
    void scheduleCapture();
    void decode(const QByteArray &packet, bool hevc);
    Session &m_session;
    DesktopView &m_view;
    QQuickWindow &m_window;
    NativeInput m_input;
    std::unique_ptr<DisplayMode> m_display;
    AudioEngine m_audio;
    QTimer m_schedule;
    QTimer m_cursorTimer;
    std::optional<sr::wire::Cursor> m_lastCursor;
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
    const bool m_refine = qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_REFINE") != 1;
    qint64 m_refineAfter = 0;
    bool m_busy = false;
    bool m_waitingForSlot = false;
    bool m_hotkey = false;
    bool m_watchLock = false;
    bool m_watchMouse = false;
};
