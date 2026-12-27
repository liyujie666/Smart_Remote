#include "bridge.h"
#include "capture.h"
#include "console/console_status.h"
#include "codec.h"
#include <QPainter>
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

// Query access only. Never switch desktops or change Windows security settings.
bool normalDesktop()
{
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;
    wchar_t name[64] = {};
    DWORD length = 0;
    const bool available = GetUserObjectInformationW(input, UOI_NAME, name, sizeof(name), &length)
                           && _wcsicmp(name, L"Default") == 0;
    CloseDesktop(input);
    return available;
}

bool attachedSession()
{
    LPWSTR info = nullptr;
    DWORD size = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION,
                                     WTSConnectState, &info, &size)) return false;
    const bool active = size >= sizeof(WTS_CONNECTSTATE_CLASS) &&
                        *reinterpret_cast<WTS_CONNECTSTATE_CLASS *>(info) == WTSActive;
    WTSFreeMemory(info);
    return active;
}

// A self-contained JPEG works with existing viewers. Never use a cached
// screenshot of the desktop, even as a background for the lock message.
QByteArray lockedFrame()
{
    QImage frame(960, 540, QImage::Format_RGB32);
    frame.fill(QColor("#101b31"));
    QPainter painter(&frame);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor("#94b7ff"), 6));
    painter.drawRoundedRect(QRectF(462, 122, 36, 48), 18, 18);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#94b7ff"));
    painter.drawRoundedRect(QRectF(448, 146, 64, 49), 8, 8);
    painter.setBrush(QColor("#101b31"));
    painter.drawEllipse(QPointF(480, 170), 6, 6);
    auto text = [&](int top, int size, const QColor &color, const QString &label, bool bold = false) {
        QFont font(QStringLiteral("Microsoft YaHei UI"));
        font.setPixelSize(size);
        font.setBold(bold);
        painter.setFont(font);
        painter.setPen(color);
        painter.drawText(QRect(16, top, frame.width() - 32, 52), Qt::AlignCenter, label);
    };
    text(222, 34, Qt::white, QStringLiteral("Windows 桌面已锁定"), true);
    text(291, 23, QColor("#c2d2ef"), QStringLiteral("连接已保留，电脑解锁后自动恢复画面和控制"));
    text(350, 19, QColor("#99b0d3"), QStringLiteral("当前版本需在被控电脑上解锁，请勿在聊天或普通输入栏中填写密码"));
    painter.end();
    return codec::encode(frame, 540, 86);
}
}

class MediaWorker : public QObject {
public:
    Bridge::Grab grab;
    QByteArray protectedFrame;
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
    connect(&session, &Session::desktopChanged, this, [this] {
        if (m_session.state() == Session::Sharing) {
            // Fence all in-flight work, discard DXGI/encoder references and
            // produce an independent first frame on the new desktop.
            changed();
            if (!m_session.desktopLocked()) {
                m_resumeAfterAcks = m_session.m_host.stream().pendingCount() + 1;
                m_captureGraceUntil = m_clock.elapsed() + 5000;
            }
        } else if (!m_session.desktopLocked() && m_session.state() == Session::Idle) {
            restoreDesktop(3);
        }
    });
    connect(&session, &Session::remoteLockChanged, this, [this] {
        ++m_viewRevision;
        m_view.resetInput();
        m_view.present({});
    });
    connect(&session, &Session::desktopModeRequested, this, [this](QSize pixels) { switchDesktop(pixels); });
    connect(&session, &Session::frameReceived, this, &Bridge::decode);
    connect(&session, &Session::audioChanged, this, [this] {
        const auto mode = m_session.desktopLocked() || m_session.remoteLocked() ||
            !m_session.audioAllowed() ? AudioEngine::Off :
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
        if (inputReady() && !m_input.apply(event)) m_session.inputBlocked();
    };
    connect(&session, &Session::inputReceived, this, forwardInput);
    connect(&session, &Session::textReceived, this, [this](const QString &text) {
        if (inputReady() && !m_input.applyText(text)) m_session.inputBlocked();
    });
    connect(&session, &Session::filePanelInput, this, [this, forwardInput](const wire::Input &event) {
        if (!inputReady()) return;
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
    ProcessIdToSessionId(GetCurrentProcessId(), &m_sessionId);
    if (!m_worker->grab) {
        QCoreApplication::instance()->installNativeEventFilter(this);
        m_watchLock = WTSRegisterSessionNotification(reinterpret_cast<HWND>(m_window.winId()),
                                                     NOTIFY_FOR_THIS_SESSION);
        connect(&m_desktopCheck, &QTimer::timeout, this, &Bridge::refreshDesktopAccess);
        m_desktopCheck.start(1000);
        refreshDesktopAccess();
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

void Bridge::refreshDesktopAccess()
{
    using sr::console::State;
    const State state = sr::console::readState();
    const bool offline = m_suspended || m_detached || !attachedSession() ||
                         state == State::Disconnected;
    const bool waiting = state != State::Absent && state != State::Unlocked;
    m_session.desktopState(offline || waiting || m_lockNotified || !normalDesktop(), offline);
    QString message;
    switch (state) {
    case State::Absent: message = QStringLiteral("未安装，使用应用内锁屏检测"); break;
    case State::Unavailable: message = QStringLiteral("服务不可用，暂停共享。请启动服务或卸载此组件"); break;
    case State::Unknown: message = QStringLiteral("等待核实控制台状态，已暂停共享"); break;
    case State::Disconnected: message = QStringLiteral("当前会话不在本机控制台，已暂停共享"); break;
    case State::Locked: message = QStringLiteral("检测到锁屏"); break;
    case State::Unlocked: message = QStringLiteral("运行中"); break;
    }
    if (m_window.property("consoleStatus").toString() != message)
        m_window.setProperty("consoleStatus", message);
}

bool Bridge::inputReady()
{
    return !m_session.desktopLocked() && !m_switching && !m_resumeAfterAcks &&
           (m_worker->grab || normalDesktop());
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
    if (msg->message == WM_WTSSESSION_CHANGE && DWORD(msg->lParam) == m_sessionId) {
        switch (msg->wParam) {
        case WTS_SESSION_LOCK:
            m_lockNotified = true;
            m_session.desktopState(true, m_detached || m_suspended);
            break;
        case WTS_CONSOLE_DISCONNECT: case WTS_REMOTE_DISCONNECT: case WTS_SESSION_LOGOFF:
            m_detached = true;
            m_session.desktopState(true, true);
            break;
        case WTS_SESSION_UNLOCK: case WTS_CONSOLE_CONNECT: case WTS_REMOTE_CONNECT:
            m_detached = m_lockNotified = false;
            if (m_worker->grab) m_session.desktopState(false, m_suspended);
            else refreshDesktopAccess();
            break;
        }
    }
    if (msg->message == WM_POWERBROADCAST) {
        if (msg->wParam == PBT_APMSUSPEND) {
            m_suspended = true;
            m_session.desktopState(true, true);
        } else if (msg->wParam == PBT_APMRESUMEAUTOMATIC || msg->wParam == PBT_APMRESUMESUSPEND) {
            m_suspended = false;
            if (m_worker->grab) m_session.desktopState(m_lockNotified, m_detached);
            else refreshDesktopAccess();
        }
    }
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
    watchLocalMouse(!m_worker->grab && !m_session.desktopLocked() &&
                    m_session.state() == Session::Sharing && m_session.controlAllowed());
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
        if (!m_session.desktopLocked() && m_display && m_session.canSwitchDisplay()) {
            m_session.reportDesktopMode({}, m_display->currentPixels(), true);
            if (m_session.state() != Session::Sharing) return;
        }
        if (!m_worker->grab && !m_session.desktopLocked())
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
    if (m_session.desktopLocked()) {
        if (pixels.isEmpty()) restoreDesktop(retries);
        else m_session.reportDesktopMode(pixels, {}, false);
        return;
    }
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
            m_resumeAfterAcks = m_session.m_host.stream().pendingCount() + 1;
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
        const int wait = m_session.m_host.stream().pacingWait(m_session.m_clock.elapsed());
        m_schedule.start(wait > 0 ? wait : 8);
        return;
    }
    m_waitingForSlot = false;
    const auto settings = m_session.videoSettings();
    // Control sessions already have a responsive local cursor. A viewer
    // without input permission still needs to see the presenter's pointer.
    const bool includePointer = !m_session.controlAllowed();
    const auto now = m_clock.nsecsElapsed();
    const bool locked = m_session.desktopLocked();
    const auto period = locked ? 2000000000LL : 1000000000LL / settings.fps;
    // Absolute deadlines preserve fractional frame periods (e.g. 16.67 ms).
    // Never enqueue multiple grabs to catch up after a slow encode.
    if (now - m_deadline >= period) m_deadline = now;
    m_deadline += period;
    m_busy = true;
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, settings, includePointer, locked] {
        if (locked) {
            if (m_worker->protectedFrame.isEmpty()) m_worker->protectedFrame = lockedFrame();
            QMetaObject::invokeMethod(this, [this, generation, packet = m_worker->protectedFrame] {
                if (generation != m_generation || !m_session.desktopLocked()) return;
                m_busy = false;
                if (packet.isEmpty()) return m_session.finish(tr("无法生成锁屏提示画面。"));
                m_session.deliverEncoded(packet);
                if (generation == m_generation) scheduleCapture();
            });
            return;
        }
        QString error;
        QString backend;
        QImage frame;
        const bool refresh = settings.displayLimit != m_worker->lastDisplayLimit
            || settings.height != m_worker->lastHeight;
        if (m_worker->grab) {
            frame = m_worker->grab(error, includePointer, refresh);
        } else if (normalDesktop()) {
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
            if (!m_worker->grab && !normalDesktop()) {
                m_session.desktopState(true, m_detached || m_suspended);
                return;
            }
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
    const auto frame = m_session.m_viewer.latestFrame();
    const auto revision = m_viewRevision;
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, packet, hardware, frame, revision] {
        const auto image = m_worker->decoder.decode(packet, hardware);
        const auto codec = m_worker->decoder.backend();
        QMetaObject::invokeMethod(this, [this, generation, image, codec, frame, revision] {
            if (generation != m_generation) return;
            if (image.isNull()) {
                m_session.finish(tr("收到无法解码的画面，已断开。"));
                return;
            }
            m_session.setBackend(codec);
            // A quick lock/unlock can cross two boundaries during one decode.
            // Retire that frame in order, but never put it back on the screen.
            if (revision == m_viewRevision) m_view.present(image);
            m_session.completeFrame(frame);
        });
    });
}
