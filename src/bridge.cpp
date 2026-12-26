#include "bridge.h"
#include "capture.h"
#include "video.h"
#include "desktopview.h"
#include "session.h"
#include <QCoreApplication>
#include <QQuickWindow>
#include <windows.h>
#include <hidusage.h>
#include <wtsapi32.h>

namespace {
constexpr int StopId = 0x5352;
}

class MediaWorker : public QObject {
public:
    Bridge::Grab grab;
    std::unique_ptr<DesktopCapture> source;
    QSize lastDisplayLimit;
    int lastHeight = 0;
    codec::VideoEncoder encoder;
    codec::VideoDecoder decoder;
};

Bridge::Bridge(Session &session, DesktopView &view, QQuickWindow &window)
    : Bridge(session, view, window, {}, {}, std::make_unique<DisplayMode>())
{}

Bridge::Bridge(Session &session, DesktopView &view, QQuickWindow &window,
               Grab grab, NativeInput::Send send, std::unique_ptr<DisplayMode> display)
    : m_session(session), m_view(view), m_window(window), m_input(std::move(send)),
      m_display(std::move(display)), m_worker(new MediaWorker)
{
    m_worker->grab = std::move(grab);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.start();
    m_schedule.setSingleShot(true);
    m_schedule.setTimerType(Qt::PreciseTimer);
    connect(&m_schedule, &QTimer::timeout, this, &Bridge::capture);
    const auto timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (timer) {
        m_precision.setHandle(timer);
        connect(&m_precision, &QWinEventNotifier::activated, this, &Bridge::capture);
    }
    connect(&session, &Session::frameAcknowledged, this, [this] {
        if (m_resumeAfterAcks > 0) --m_resumeAfterAcks;
        if (m_waitingForSlot && m_session.canSendFrame()) {
            m_schedule.stop();
            capture();
        }
    });
    connect(&session, &Session::stateChanged, this, &Bridge::changed);
    connect(&session, &Session::desktopModeRequested, this, [this](QSize pixels) { switchDesktop(pixels); });
    connect(&session, &Session::frameReceived, this, &Bridge::decode);
    connect(&session, &Session::audioChanged, this, [this] {
        const auto mode = !m_session.audioAllowed() ? AudioEngine::Off :
            m_session.state() == Session::Sharing ? AudioEngine::Capture : AudioEngine::Playback;
        m_audio.setMode(mode);
        m_audio.setMuted(m_session.muted());
    });
    connect(&m_audio, &AudioEngine::packetReady, &session, &Session::sendAudio);
    connect(&session, &Session::audioReceived, &m_audio, &AudioEngine::play);
    connect(&m_audio, &AudioEngine::failed, this, [this](const QString &error) {
        if (m_session.state() == Session::Sharing) m_session.stopAudio();
        else m_session.setMuted(true);
        m_session.inform(error);
    });
    connect(&view, &DesktopView::userInput, &session, &Session::sendInput);
    connect(&view, &DesktopView::releaseRequested, &session, &Session::releaseInput);
    const auto forwardInput = [this](const wire::Input &event) {
        if (!m_switching && !m_resumeAfterAcks && !m_input.apply(event)) m_session.inputBlocked();
    };
    connect(&session, &Session::inputReceived, this, forwardInput);
    connect(&session, &Session::textReceived, this, [this](const QString &text) {
        if (m_switching || m_resumeAfterAcks || !m_input.applyText(text)) m_session.inputBlocked();
    });
    connect(&session, &Session::filePanelInput, this, [this, forwardInput](const wire::Input &event) {
        if (m_switching || m_resumeAfterAcks) return;
        switch (m_input.panelAction(event)) {
        case NativeInput::PanelAction::Forward: forwardInput(event); break;
        case NativeInput::PanelAction::Dismiss: emit m_session.transfer()->dismissRequested(); break;
        case NativeInput::PanelAction::Ignore: break;
        }
    });
    connect(&session, &Session::releaseRequested, this, [this] { m_input.release(); });
    connect(&window, &QWindow::activeChanged, this, [this] {
        if (!m_window.isActive()) m_view.resetInput();
    });
    if (!m_worker->grab) {
        QCoreApplication::instance()->installNativeEventFilter(this);
        m_watchLock = WTSRegisterSessionNotification(reinterpret_cast<HWND>(m_window.winId()),
                                                     NOTIFY_FOR_THIS_SESSION);
    }
}

Bridge::~Bridge()
{
    watchLocalMouse(false);
    if (auto timer = m_precision.handle()) {
        m_precision.setEnabled(false);
        m_precision.setHandle(nullptr);
        CloseHandle(timer);
    }
    QCoreApplication::instance()->removeNativeEventFilter(this);
    const auto hwnd = reinterpret_cast<HWND>(m_window.winId());
    if (m_hotkey) UnregisterHotKey(hwnd, StopId);
    if (m_watchLock) WTSUnRegisterSessionNotification(hwnd);
    m_input.release();
    m_audio.setMode(AudioEngine::Off);
    m_thread.quit();
    m_thread.wait();
}

void Bridge::watchLocalMouse(bool enable)
{
    if (m_watchMouse == enable) return;
    // Keep receiving device input when another app has focus or we are in
    // the tray. Do not suppress the normal Windows mouse messages.
    const RAWINPUTDEVICE mouse{HID_USAGE_PAGE_GENERIC, HID_USAGE_GENERIC_MOUSE,
        DWORD(enable ? RIDEV_INPUTSINK : RIDEV_REMOVE),
        enable ? reinterpret_cast<HWND>(m_window.winId()) : nullptr};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)) && enable) {
        m_session.inform(tr("无法检测本机鼠标活动，双方同时操作时可能出现光标抖动。"));
        return;
    }
    m_watchMouse = enable;
    m_input.resetLocalMouse();
}

bool Bridge::nativeEventFilter(const QByteArray &, void *message, qintptr *result)
{
    const auto *msg = static_cast<MSG *>(message);
    if (msg->message == WM_INPUT && m_watchMouse) {
        RAWINPUT input{};
        UINT size = sizeof(input);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT, &input,
                            &size, sizeof(RAWINPUTHEADER)) == sizeof(input)
            && input.header.dwType == RIM_TYPEMOUSE)
            m_input.observeMouse(input.data.mouse);
        return false; // Let Windows clean up foreground WM_INPUT messages.
    }
    if (msg->message == WM_HOTKEY && msg->wParam == StopId && m_hotkey) {
        m_session.stop();
        if (result) *result = 0;
        return true;
    }
    if (msg->message == WM_WTSSESSION_CHANGE) {
        if (msg->wParam == WTS_SESSION_UNLOCK) {
            m_session.m_locked = false;
            m_session.syncAvailability();
            if (m_session.state() == Session::Idle) restoreDesktop(3);
        }
        if (msg->wParam == WTS_SESSION_LOCK || msg->wParam == WTS_CONSOLE_DISCONNECT
            || msg->wParam == WTS_REMOTE_DISCONNECT) {
            m_session.m_locked = true;
            m_session.stop();
            m_session.syncAvailability();
        }
    }
    if (msg->message == WM_POWERBROADCAST && msg->wParam == PBT_APMSUSPEND)
        m_session.stop();
    return false;
}

void Bridge::changed()
{
    // Work completing after disconnect must never enter a new session.
    ++m_generation;
    m_switching = false;
    m_resumeAfterAcks = 0;
    m_captureGraceUntil = 0;
    m_waitingForSlot = m_busy = false;
    m_schedule.stop();
    if (auto timer = m_precision.handle()) {
        m_precision.setEnabled(false);
        CancelWaitableTimer(timer);
    }
    m_input.release();
    watchLocalMouse(!m_worker->grab && m_session.state() == Session::Sharing && m_session.controlAllowed());
    // A failed restoration from the last connection must also be retried
    // when a new connection arrives before the retry timer has fired.
    restoreDesktop(3);
    m_view.present({});
    m_window.setProperty("captureBackend", QString());
    QMetaObject::invokeMethod(m_worker, [worker = m_worker] {
        worker->source.reset();
        worker->lastHeight = 0;
        worker->lastDisplayLimit = {};
        worker->encoder.reset();
        worker->decoder.reset();
    });
    const auto hwnd = reinterpret_cast<HWND>(m_window.winId());
    if (m_hotkey) UnregisterHotKey(hwnd, StopId);
    m_hotkey = false;
    if (m_session.state() == Session::Sharing) {
        if (m_display && m_session.canSwitchDisplay()) {
            m_session.reportDesktopMode({}, m_display->currentPixels(), true);
            if (m_session.state() != Session::Sharing) return;
        }
        if (!m_worker->grab)
            m_hotkey = RegisterHotKey(hwnd, StopId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F8);
        m_clock.start();
        m_deadline = 0;
        m_schedule.start(0);
    }
    m_window.setProperty("hotkeyActive", m_hotkey);
}

void Bridge::restoreDesktop(int attempts)
{
    if (!m_display || !m_display->active()) return;
    QString error;
    if (m_display->restore(error)) return;
    // A locked desktop or a driver in transition can temporarily reject the restore.
    QTimer::singleShot(1000, this, [this, generation = m_generation, revision = m_modeRevision, attempts, error] {
        if (generation != m_generation || revision != m_modeRevision || !m_display->active()) return;
        if (attempts > 0 && m_session.state() == Session::Sharing && m_session.canSwitchDisplay())
            switchDesktop({}, attempts - 1);
        else if (attempts > 0) restoreDesktop(attempts - 1);
        else m_session.inform(error);
    });
}

void Bridge::switchDesktop(QSize pixels, int retries)
{
    if (m_session.state() != Session::Sharing || !m_session.canSwitchDisplay()) return;
    if (!m_display) return m_session.reportDesktopMode(pixels, {}, false);
    if (m_switching) {
        // The timer always uses the most recent monitor request.
        m_session.m_modeTimer.start(250);
        return;
    }
    ++m_modeRevision;
    m_switching = true;
    m_input.release();
    m_schedule.stop();
    m_waitingForSlot = false;
    // Drain any in-flight encode before releasing DXGI. A late completion must
    // never change the display after disconnect or in another session.
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, pixels, retries] {
        m_worker->source.reset();
        m_worker->lastHeight = 0;
        m_worker->encoder.reset();
        QMetaObject::invokeMethod(this, [this, generation, pixels, retries] {
            if (generation != m_generation) return;
            QString error;
            const bool ok = m_display->apply(pixels, error);
            if (generation != m_generation) {
                restoreDesktop(3);
                return;
            }
            const bool retryRestore = !ok && m_display->active() && retries > 0;
            if (retryRestore) {
                QTimer::singleShot(1000, this, [this, generation, revision = m_modeRevision, retries] {
                    if (generation == m_generation && revision == m_modeRevision && m_display->active())
                        switchDesktop({}, retries - 1);
                });
            }
            if (!ok && (!pixels.isEmpty() || !retryRestore)) m_session.inform(error);
            // The peer can still be looking at an old layout. ACKs are ordered,
            // so wait for all previous frames plus the first updated desktop.
            m_resumeAfterAcks = m_session.m_stream.pendingCount() + 1;
            m_switching = false;
            m_captureGraceUntil = m_clock.elapsed() + 3000;
            m_deadline = m_clock.nsecsElapsed();
            if (!pixels.isEmpty() || !retryRestore)
                m_session.reportDesktopMode(pixels, m_display->currentPixels(), ok);
            if (generation == m_generation) m_schedule.start(60);
        });
    });
}

void Bridge::scheduleCapture()
{
    if (m_switching) return;
    const auto remaining = m_deadline - m_clock.nsecsElapsed();
    if (remaining <= 0) return capture();
    if (auto timer = m_precision.handle()) {
        LARGE_INTEGER due{};
        due.QuadPart = -((remaining + 99) / 100); // Relative, in 100 ns units.
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            if (!m_precision.isEnabled()) m_precision.setEnabled(true);
            return;
        }
    }
    m_schedule.start(int((remaining + 999999) / 1000000));
}

void Bridge::capture()
{
    if (m_busy || m_switching || m_session.state() != Session::Sharing) return;
    if (!m_session.canSendFrame()) {
        m_waitingForSlot = true;
        // ACKs can wake us early. Avoid polling every 8 ms through a known
        // JPEG or large H.264 frame pacing interval.
        const int wait = m_session.m_stream.pacingWait(m_session.m_clock.elapsed());
        m_schedule.start(wait > 0 ? wait : 8);
        return;
    }
    m_waitingForSlot = false;
    const auto settings = m_session.videoSettings();
    // Control sessions already have a responsive local cursor. A viewer
    // without input permission still needs to see the presenter's pointer.
    const bool includePointer = !m_session.controlAllowed();
    const auto now = m_clock.nsecsElapsed();
    const auto period = 1000000000LL / settings.fps;
    // Absolute deadlines preserve fractional frame periods (e.g. 16.67 ms).
    // Never enqueue multiple grabs to catch up after a slow encode.
    if (now - m_deadline >= period) m_deadline = now;
    m_deadline += period;
    m_busy = true;
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, settings, includePointer] {
        QString error;
        QString backend;
        QImage frame;
        const bool refresh = settings.displayLimit != m_worker->lastDisplayLimit
            || settings.height != m_worker->lastHeight;
        if (m_worker->grab) {
            frame = m_worker->grab(error, includePointer, refresh);
        } else {
            if (!m_worker->source) m_worker->source = std::make_unique<DesktopCapture>();
            frame = m_worker->source->grab(error, includePointer, refresh);
            backend = m_worker->source->backend() == DesktopCapture::Backend::Dxgi ?
                QStringLiteral("DXGI") : QStringLiteral("GDI");
        }
        if (!frame.isNull()) {
            m_worker->lastDisplayLimit = settings.displayLimit;
            m_worker->lastHeight = settings.height;
        }
        const auto packet = m_worker->encoder.encode(frame, settings);
        const auto codec = m_worker->encoder.backend();
        if (!frame.isNull() && packet.isEmpty()) error = tr("画面编码失败，请检查视频组件。");
        QMetaObject::invokeMethod(this, [this, generation, packet, error, backend, codec] {
            if (generation != m_generation) return;
            m_busy = false;
            if (!backend.isEmpty() && m_window.property("captureBackend").toString() != backend)
                m_window.setProperty("captureBackend", backend);
            if (!error.isEmpty()) {
                if (m_switching) return;
                if (m_clock.elapsed() < m_captureGraceUntil) {
                    QMetaObject::invokeMethod(m_worker, [worker = m_worker] {
                        worker->source.reset();
                        worker->encoder.reset();
                        worker->lastHeight = 0;
                    });
                    m_schedule.start(150);
                    return;
                }
                return m_session.finish(error);
            }
            if (!packet.isEmpty()) {
                m_captureGraceUntil = 0;
                m_session.setBackend(codec);
                m_session.deliverEncoded(packet);
            }
            if (generation == m_generation) scheduleCapture();
        });
    });
}

void Bridge::decode(const QByteArray &packet)
{
    const auto hardware = m_session.videoSettings().hardware;
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, packet, hardware] {
        const auto image = m_worker->decoder.decode(packet, hardware);
        const auto codec = m_worker->decoder.backend();
        QMetaObject::invokeMethod(this, [this, generation, image, codec] {
            if (generation != m_generation) return;
            if (image.isNull()) {
                m_session.finish(tr("收到无法解码的画面，已断开。"));
                return;
            }
            m_session.setBackend(codec);
            m_view.present(image);
            m_session.frameDecoded();
        });
    });
}
