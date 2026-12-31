#include "bridge.h"
#include "capture.h"
#include "console/agent_ipc.h"
#include "console/console_status.h"
#include "codec.h"
#include <QPainter>
#include "video.h"
#include "desktopview.h"
#include "displayqueue.h"
#include "lan.h"
#include "session.h"
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QQuickWindow>
#include <algorithm>
#include <atomic>
#include <windows.h>
#include <dxgi1_3.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <hidusage.h>
#include <wtsapi32.h>

namespace {
Q_LOGGING_CATEGORY(bridgeVideo, "smartremote.video", QtInfoMsg)

// Copy the monotonic timer with each queued job, keeping all session state on
// the GUI thread. Disabled tracing never reads the clock on the media worker.
struct MediaTrace {
    QElapsedTimer timer;
    qint64 started = 0, captured = 0, done = 0;
    qint64 us() const { return timer.isValid() ? timer.nsecsElapsed() / 1000 : 0; }
};

constexpr int StopId = 0x5352;

using sr::console::normalDesktop;
using sr::console::DesktopAgent;

quintptr desktopCursor()
{
    CURSORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetCursorInfo(&info) || !(info.flags & CURSOR_SHOWING)) return 0;
    return quintptr(info.hCursor);
}

sr::wire::Cursor cursorShape(quintptr handle)
{
    using sr::wire::Cursor;
    if (!handle) return Cursor::Arrow;
    // Shared system handles only. Never copy application-owned cursor images.
    static const struct { HCURSOR handle; Cursor shape; } shapes[] = {
        {LoadCursorW(nullptr, IDC_IBEAM), Cursor::Text},
        {LoadCursorW(nullptr, IDC_HAND), Cursor::Hand},
        {LoadCursorW(nullptr, IDC_CROSS), Cursor::Cross},
        {LoadCursorW(nullptr, IDC_SIZEALL), Cursor::Move},
        {LoadCursorW(nullptr, IDC_SIZEWE), Cursor::Horizontal},
        {LoadCursorW(nullptr, IDC_SIZENS), Cursor::Vertical},
        {LoadCursorW(nullptr, IDC_SIZENWSE), Cursor::NWSE},
        {LoadCursorW(nullptr, IDC_SIZENESW), Cursor::NESW},
        {LoadCursorW(nullptr, IDC_NO), Cursor::Forbidden},
        {LoadCursorW(nullptr, IDC_WAIT), Cursor::Wait},
    };
    for (const auto &entry : shapes)
        if (handle == quintptr(entry.handle)) return entry.shape;
    return Cursor::Arrow;
}

// A self-contained JPEG works with existing viewers. Never use a cached
// screenshot of the desktop, even as a background for the lock message.
QByteArray pausedFrame(bool locked)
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
    text(222, 34, Qt::white, locked ? QStringLiteral("Windows 桌面已锁定") :
                                    QStringLiteral("桌面共享已暂停"), true);
    text(291, 23, QColor("#c2d2ef"), locked ?
         QStringLiteral("请在被控电脑上解锁，连接将自动恢复") :
         QStringLiteral("连接已保留，确认普通桌面可用后自动恢复"));
    text(350, 19, QColor("#99b0d3"), QStringLiteral("请勿在聊天或普通输入栏中填写 Windows 密码"));
    painter.end();
    return codec::encode(frame, 540, 86);
}
}

class MediaWorker : public QObject {
public:
    Bridge::Grab grab;
    QByteArray lockedFrame, pausedFrame;
    std::unique_ptr<DesktopCapture> source;
    std::unique_ptr<DesktopAgent> agent;
    void resetCapture()
    {
        agent.reset();
        source.reset();
        lastHeight = 0;
        lastDisplayLimit = {};
        idle.invalidate();
        encoder.reset();
    }
    QElapsedTimer idle;
    std::atomic<quint64> inputEpoch{0};
    qint64 nextRefinement = 0;
    int unchanged = 0;
    QByteArray encode(const QImage &frame, const codec::VideoSettings &settings,
                      bool verifiedUnchanged, bool mayRefine, quint64 epoch)
    {
        if (!frame.isNull()) {
            const bool moving = idle.isValid() && idle.elapsed() < 220;
            const bool initial = !idle.isValid();
            auto bytes = encoder.encode(frame, settings);
            unchanged = 0;
            // Isolated tiny changes (blinking caret, clock) must not restart
            // a new burst on each tick. A new page or motion can rearm it.
            nextRefinement = initial || moving || bytes.size() >= 8192 ? 260 : -1;
            idle.start();
            return bytes;
        }
        if (!verifiedUnchanged) nextRefinement = -1;
        if (!idle.isValid() || nextRefinement < 0) return {};
        const auto ms = idle.elapsed();
        if (ms > 4000) {
            nextRefinement = -1;
            return {};
        }
        if (++unchanged < 2 || !mayRefine || ms < nextRefinement || inputEpoch.load() != epoch) return {};
        auto bytes = encoder.refine(settings);
        if (bytes.isEmpty()) nextRefinement = -1;
        else nextRefinement = ms + std::max<qint64>(85, 16 * bytes.size() / settings.bitrateKbps);
        return bytes;
    }
    QSize lastDisplayLimit;
    int lastHeight = 0;
    bool lastHevc = false;
    bool rejectHevc = false;
    codec::VideoEncoder encoder;
    codec::VideoDecoder decoder;
    const bool coalesce = qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_COALESCE") != 1;
    std::atomic<quint64> latestReceived{0};
    QElapsedTimer displayClock;
    codec::DisplayQueue display;
};

Bridge::Bridge(Session &session, DesktopView &view, QQuickWindow &window)
    : Bridge(session, view, window, {}, {}, std::make_unique<DisplayMode>(), desktopCursor)
{}

Bridge::Bridge(Session &session, DesktopView &view, QQuickWindow &window,
               Grab grab, NativeInput::Send send, std::unique_ptr<DisplayMode> display, CursorHandle cursor)
    : m_session(session), m_view(view), m_window(window), m_input(send),
      m_display(std::move(display)), m_worker(new MediaWorker)
{
    // Rebuilding a graphics device on every quick hide/show can leave more
    // driver allocations than keeping the window alive. Trim only on idle.
    m_idleTray.setSingleShot(true);
    m_idleTray.setInterval(2000);
    if (!session.m_primary)
        connect(&window, &QWindow::visibilityChanged, this, &Bridge::updateWindowCache);
    connect(&m_idleTray, &QTimer::timeout, this, [this] {
        if (m_session.state() != Session::Idle || m_window.isVisible()) return;
        m_window.setPersistentSceneGraph(false);
        m_window.setPersistentGraphics(false);
        m_window.releaseResources();
    });
    m_worker->grab = std::move(grab);
    m_schedule.setSingleShot(true);
    m_schedule.setTimerType(Qt::PreciseTimer);
    connect(&m_schedule, &QTimer::timeout, this, &Bridge::capture);
    // DXGI can report an unchanged desktop throughout a pointer movement.
    // Shape hints travel separately, without queueing behind a congested link.
    connect(&m_cursorTimer, &QTimer::timeout, this, [this, cursor] {
        if (m_session.m_state != Session::Sharing || !m_session.controlAllowed() ||
            !inputReady() || m_session.queuedBytes() > 256 * 1024) return;
        const auto shape = cursorShape(cursor ? cursor() : 0);
        if (shape == m_lastCursor) return;
        m_lastCursor = shape;
        m_session.send(wire::Type::CursorShape, QByteArray(1, char(shape)));
    });
    const auto timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (timer) {
        m_precision.setHandle(timer);
        connect(&m_precision, &QWinEventNotifier::activated, this, &Bridge::capture);
    }
    connect(&session, &Session::frameAcknowledged, this, [this](bool rejectedHevc) {
        // A separate input path may overtake a frame ACK. Discard datagrams
        // from the old layout before accepting actions on the new desktop.
        // A rejected first picture of the new layout cannot reopen input.
        // Consume older slots but keep the final slot until a usable picture.
        if (m_resumeAfterAcks > 0 && (m_resumeAfterAcks > 1 || !rejectedHevc) &&
            !--m_resumeAfterAcks && m_session.m_control.active()) {
            emit m_session.releaseRequested();
            if (!m_session.renewControl()) return;
        }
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
    // Additional approved viewers need their own decoder feedback and
    // encoder history. The primary owns the OS hooks and console observer.
    connect(&session, &Session::releaseRequested, this, [this] { m_input.release(); });
    const auto forwardInput = [this](const wire::Input &event) {
        if (inputReady() && !m_input.apply(event)) m_session.inputBlocked();
    };
    const auto deferRefinement = [this] {
        ++m_worker->inputEpoch; // Also cancel a refinement waiting for grab/IPC.
        if (m_clock.isValid()) m_refineAfter = m_clock.elapsed() + 300;
    };
    connect(&session, &Session::inputReceived, this, forwardInput);
    connect(&session, &Session::inputReceived, this, deferRefinement);
    connect(&session, &Session::textReceived, this, deferRefinement);
    connect(&session, &Session::textReceived, this, [this](const QString &text) {
        if (inputReady() && !m_input.applyText(text)) m_session.inputBlocked();
    });
    // Allow controllers to work outside our window. Inside, consume the
    // dismissal click before it can activate a file or roster action.
    const auto panelInput = [this, forwardInput, deferRefinement](const wire::Input &event) {
        deferRefinement();
        if (!inputReady()) return;
        switch (m_input.panelAction(event)) {
        case NativeInput::PanelAction::Forward: forwardInput(event); break;
        case NativeInput::PanelAction::Dismiss:
            if (auto *root = m_session.group(); root->m_managing) emit root->dismissControllerPanel();
            else emit m_session.transfer()->dismissRequested();
            break;
        case NativeInput::PanelAction::Ignore: break;
        }
    };
    connect(&session, &Session::controllerPanelInput, this, panelInput);
    if (session.m_primary) return;
    connect(&session, &Session::filePanelInput, this, panelInput);
    connect(&session, &Session::controllerAdded, this, [this, send, cursor](Session *stream) {
        auto *extra = new Bridge(*stream, m_view, m_window, m_worker->grab, send, {}, cursor);
        extra->setParent(this);
        extra->m_sessionId = m_sessionId;
        extra->m_binding = m_binding;
        extra->m_confirmedLock = m_confirmedLock;
        connect(stream, &QObject::destroyed, extra, [extra] { delete extra; });
    });
    connect(&session, &Session::remoteLockChanged, this, [this] {
        ++m_viewRevision;
        // Fence queued display tickets without losing H.264 references.
        QMetaObject::invokeMethod(m_worker, [worker = m_worker] { worker->display = {}; });
        m_view.resetInput();
        m_view.present({});
    });
    connect(&session, &Session::desktopModeRequested, this, [this](QSize pixels) { switchDesktop(pixels); });
    connect(&session, &Session::frameReceived, this, &Bridge::decode);
    connect(&m_view, &DesktopView::displayFailed, this, [this] {
        if (m_session.state() == Session::Viewing)
            m_session.finish(tr("无法显示远程画面，已断开。"));
    });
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
    connect(&window, &QWindow::activeChanged, this, [this] {
        if (!m_window.isActive()) m_view.resetInput();
    });
    ProcessIdToSessionId(GetCurrentProcessId(), &m_sessionId);
    if (!m_worker->grab) {
        m_physical = WTSGetActiveConsoleSessionId() == m_sessionId;
        QCoreApplication::instance()->installNativeEventFilter(this);
        m_watchLock = WTSRegisterSessionNotification(reinterpret_cast<HWND>(m_window.winId()),
                                                     NOTIFY_FOR_THIS_SESSION);
        connect(&m_desktopCheck, &QTimer::timeout, this, &Bridge::refreshDesktopAccess);
        m_desktopCheck.start(1000);
        refreshDesktopAccess();
    }
}

void Bridge::updateWindowCache()
{
    if (!m_window.isVisible()) disconnect(m_trimConnection);
    if (!m_window.isVisible() && m_session.state() == Session::Idle) {
        m_idleTray.start();
    } else {
        m_idleTray.stop();
        m_window.setPersistentGraphics(true);
        m_window.setPersistentSceneGraph(true);
    }
}

void Bridge::trimIdleGraphics()
{
    if (!m_window.isExposed() ||
        m_window.rendererInterface()->graphicsApi() != QSGRendererInterface::Direct3D11) return;
    // Trim only the driver's unused allocations, after the last UI swap.
    // Keep Qt's pipeline bindings and live scene graph intact. A state
    // change cancels the pending callback before playback can start.
    disconnect(m_trimConnection);
    m_trimConnection = connect(&m_window, &QQuickWindow::afterFrameEnd, this, [window = &m_window] {
        auto *rhi = window->rendererInterface();
        auto *device = static_cast<ID3D11Device *>(rhi->getResource(window, QSGRendererInterface::DeviceResource));
        Microsoft::WRL::ComPtr<IDXGIDevice3> dxgi;
        if (device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))) dxgi->Trim();
    }, Qt::ConnectionType(Qt::DirectConnection | Qt::SingleShotConnection));
    m_window.update();
}

Bridge::~Bridge()
{
    disconnect(m_trimConnection);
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
    if (m_worker->thread() == &m_thread) {
        m_thread.quit();
        m_thread.wait();
    } else {
        delete m_worker;
    }
}

void Bridge::refreshDesktopAccess()
{
    using sr::console::State;
    using sr::console::Desktop;
    const auto observation = sr::console::observeSession(m_sessionId);
    const auto desktop = observation.desktop(m_lockNotified, normalDesktop(), m_physical);
    m_physical = observation.physical;
    const sr::console::Binding next{observation.instance, observation.boundary, m_sessionId};
    // An old connection cannot cross a service restart or a console change.
    const bool interrupted = m_binding.interruptedBy(next) && m_session.state() != Session::Idle;
    m_binding = next;
    const bool offline = m_suspended || m_detached || desktop == Desktop::Disconnected || interrupted;
    m_confirmedLock = !offline && desktop == Desktop::Locked;
    for (auto *extra : findChildren<Bridge *>(Qt::FindDirectChildrenOnly)) {
        extra->m_binding = m_binding;
        extra->m_confirmedLock = m_confirmedLock;
    }
    m_session.desktopState(desktop != Desktop::Normal, offline);
    QString message;
    if (interrupted) message = QStringLiteral("控制台会话或状态服务已变更，原连接已结束");
    else if (offline) message = QStringLiteral("会话已断开或挂起，已停止共享");
    else if (observation.monitor == State::Unavailable)
        message = QStringLiteral("服务不可用，暂停共享。请启动服务或卸载此组件");
    else if (desktop == Desktop::Unverified) message = QStringLiteral("等待核实控制台状态，已暂停共享");
    else if (desktop == Desktop::Protected) message = QStringLiteral("普通桌面暂不可用，已暂停共享");
    else if (m_confirmedLock) message = QStringLiteral("检测到控制台锁屏");
    else if (observation.monitor == State::Absent) message = QStringLiteral("未安装，使用应用内锁屏检测");
    else if (m_binding.valid() && !m_session.elevated())
        message = QStringLiteral("运行中，普通桌面共享使用独立采集代理");
    else message = QStringLiteral("运行中");
    if (m_window.property("consoleStatus").toString() != message)
        m_window.setProperty("consoleStatus", message);
}

bool Bridge::inputReady()
{
    return !m_session.desktopLocked() && !m_switching && !m_resumeAfterAcks &&
           (!m_binding.valid() || m_sessionId == WTSGetActiveConsoleSessionId()) &&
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
            && input.header.dwType == RIM_TYPEMOUSE) {
            m_input.observeMouse(input.data.mouse);
            for (auto *extra : findChildren<Bridge *>(Qt::FindDirectChildrenOnly))
                extra->m_input.observeMouse(input.data.mouse);
        }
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
            m_confirmedLock = m_worker->grab && !m_detached && !m_suspended;
            m_session.desktopState(true, m_detached || m_suspended);
            if (!m_worker->grab) refreshDesktopAccess();
            break;
        case WTS_CONSOLE_DISCONNECT: case WTS_REMOTE_CONNECT:
        case WTS_REMOTE_DISCONNECT: case WTS_SESSION_LOGOFF:
            m_detached = true;
            m_confirmedLock = false;
            m_session.desktopState(true, true);
            break;
        case WTS_SESSION_UNLOCK: case WTS_CONSOLE_CONNECT:
            // An unlock notification cannot reattach a disconnected console.
            if (msg->wParam == WTS_CONSOLE_CONNECT) m_detached = false;
            m_lockNotified = m_confirmedLock = false;
            if (m_worker->grab) m_session.desktopState(false, m_suspended || m_detached);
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
    disconnect(m_trimConnection);
    if (!m_session.m_primary) updateWindowCache();
    // Work completing after disconnect must never enter a new session.
    ++m_generation;
    m_session.resetVideoContent();
    m_refineAfter = 0;
    m_switching = false;
    m_resumeAfterAcks = 0;
    m_captureGraceUntil = 0;
    m_waitingForSlot = m_busy = false;
    m_schedule.stop();
    m_cursorTimer.stop();
    m_lastCursor.reset();
    if (auto timer = m_precision.handle()) {
        m_precision.setEnabled(false);
        CancelWaitableTimer(timer);
    }
    m_input.release();
    watchLocalMouse(!m_session.m_primary && !m_worker->grab && !m_session.desktopLocked() &&
                    m_session.state() == Session::Sharing && m_session.controlAllowed());
    // A failed restoration from the last connection must also be retried
    // when a new connection arrives before the retry timer has fired.
    if (!m_session.additionalSessions() || m_session.desktopLocked()) restoreDesktop(3);
    if (!m_session.m_primary) {
        m_view.present({});
        m_window.setProperty("captureBackend", QString());
    }
    // Until consent, the empty worker lives on the GUI thread. No video
    // events are queued and no media thread or event loop is needed yet.
    if (m_worker->thread() != &m_thread &&
        (m_session.m_state == Session::Sharing || m_session.m_state == Session::Viewing)) {
        m_worker->moveToThread(&m_thread);
        connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
        m_thread.start();
    }
    if (m_session.state() == Session::Waiting) trimIdleGraphics();
    const bool retiring = !m_session.m_primary && m_session.state() == Session::Idle && m_thread.isRunning();
    QMetaObject::invokeMethod(m_worker, [this, worker = m_worker, retiring, generation = m_generation] {
        worker->resetCapture();
        worker->display = {};
        worker->decoder.reset();
        worker->rejectHevc = false;
        worker->lockedFrame.clear();
        worker->pausedFrame.clear();
        // Wait for media teardown and the transition back to the home
        // screen. A rapid reconnect invalidates this request.
        if (retiring) QTimer::singleShot(180, this, [this, generation] {
            if (generation == m_generation && m_session.state() == Session::Idle) trimIdleGraphics();
        });
    });
    const auto hwnd = reinterpret_cast<HWND>(m_window.winId());
    if (m_hotkey) UnregisterHotKey(hwnd, StopId);
    m_hotkey = false;
    if (m_session.state() == Session::Sharing) {
        if (m_session.m_state == Session::Sharing && m_binding.valid() && !m_session.elevated() && !m_session.desktopLocked())
            m_resumeAfterAcks = m_session.m_host.stream().pendingCount() + 1;
        if (!m_session.desktopLocked() && m_display && m_session.canSwitchDisplay()) {
            m_session.reportDesktopMode({}, m_display->currentPixels(), true);
            if (m_session.state() != Session::Sharing) return;
        }
        if (!m_session.m_primary && !m_worker->grab && !m_session.desktopLocked())
            m_hotkey = RegisterHotKey(hwnd, StopId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F8);
        if (m_session.m_state == Session::Sharing) {
            if (!m_session.desktopLocked() && m_session.controlAllowed() && m_session.m_socket &&
                lan::supportsCursorShape(*m_session.m_socket))
                m_cursorTimer.start(33);
            m_clock.start();
            m_deadline = 0;
            m_schedule.start(0);
        }
    }
    if (!m_session.m_primary) m_window.setProperty("hotkeyActive", m_hotkey);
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
    if (m_session.additionalSessions() && !m_session.desktopLocked())
        return m_session.reportDesktopMode(pixels, {}, false);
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
    emit m_session.releaseRequested();
    m_schedule.stop();
    m_waitingForSlot = false;
    // Drain any in-flight encode before releasing DXGI. A late completion must
    // never change the display after disconnect or in another session.
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, pixels, retries] {
        m_worker->resetCapture();
        QMetaObject::invokeMethod(this, [this, generation, pixels, retries] {
            if (generation != m_generation) return;
            m_session.resetVideoContent();
            if (m_session.additionalSessions()) {
                m_switching = false;
                m_session.reportDesktopMode(pixels, {}, false);
                if (generation == m_generation) m_schedule.start(0);
                return;
            }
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
    if (m_busy || m_switching || m_session.m_state != Session::Sharing) return;
    if (!m_session.canSendFrame()) {
        // ACKs can wake us early. Avoid polling every 8 ms through a known
        // JPEG or large H.264 frame pacing interval.
        const int wait = m_session.m_host.stream().pacingWait(m_session.m_clock.elapsed());
        if (!m_waitingForSlot) {
            qCDebug(bridgeVideo).nospace() << "defer seq=" << m_session.m_sentFrame + 1
                << " pending=" << m_session.m_host.stream().pendingCount()
                << " queued_bytes=" << m_session.queuedBytes() << " pacing_ms=" << wait
                << " audio_pending=" << m_session.m_pendingAudio.size();
        }
        m_waitingForSlot = true;
        m_schedule.start(wait > 0 ? wait : 8);
        return;
    }
    m_waitingForSlot = false;
    const auto settings = m_session.videoSettings();
    // Control sessions already have a responsive local cursor. A viewer
    // without input permission still needs to see the presenter's pointer.
    const bool includePointer = !m_session.controlAllowed() || m_session.group()->controllerCount() > 1;
    const auto now = m_clock.nsecsElapsed();
    const bool locked = m_session.desktopLocked();
    // Normal capture always takes priority. An optional picture can only
    // start with an empty video window and no queued traffic or mode change.
    const bool mayRefine = m_refine && !locked && !m_resumeAfterAcks &&
        !m_session.m_displayTimer.isActive() && !m_session.m_modeTimer.isActive() &&
        now / 1000000 >= m_refineAfter && !m_session.m_host.stream().pendingCount() &&
        m_session.m_pendingAudio.isEmpty() && !m_session.queuedBytes();
    const auto period = locked ? 2000000000LL : 1000000000LL / settings.fps;
    // Absolute deadlines preserve fractional frame periods (e.g. 16.67 ms).
    // Never enqueue multiple grabs to catch up after a slow encode.
    if (now - m_deadline >= period) m_deadline = now;
    m_deadline += period;
    m_busy = true;
    const bool isolated = m_binding.valid() && !m_session.elevated();
    MediaTrace trace;
    if (bridgeVideo().isDebugEnabled()) trace.timer.start();
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, settings, includePointer,
                                        locked, confirmed = m_confirmedLock, isolated, binding = m_binding,
                                        trace, mayRefine, epoch = m_worker->inputEpoch.load()]() mutable {
        if (locked) {
            auto &notice = confirmed ? m_worker->lockedFrame : m_worker->pausedFrame;
            if (notice.isEmpty()) notice = pausedFrame(confirmed);
            QMetaObject::invokeMethod(this, [this, generation, packet = notice] {
                if (generation != m_generation || !m_session.desktopLocked()) return;
                m_busy = false;
                if (packet.isEmpty()) return m_session.finish(tr("无法生成锁屏提示画面。"));
                m_session.deliverEncoded(packet);
                if (generation == m_generation) scheduleCapture();
            });
            return;
        }
        trace.started = trace.us();
        QElapsedTimer grabbing;
        grabbing.start();
        QString error;
        QString backend;
        auto result = DesktopAgent::Result::Unchanged;
        bool captured = false;
        QImage frame;
        const bool refresh = settings.displayLimit != m_worker->lastDisplayLimit
            || settings.height != m_worker->lastHeight || settings.hevc != m_worker->lastHevc;
        if (m_worker->grab) {
            frame = m_worker->grab(error, includePointer, refresh);
            captured = true;
        } else if (isolated) {
            if (!m_worker->agent) m_worker->agent = std::make_unique<DesktopAgent>(binding);
            auto delivery = m_worker->agent->grab(includePointer, refresh);
            result = delivery.result;
            captured = result == DesktopAgent::Result::Image || result == DesktopAgent::Result::Unchanged;
            frame = std::move(delivery.image);
            backend = std::move(delivery.backend);
            if (result == DesktopAgent::Result::Failed)
                error = QStringLiteral("独立桌面采集代理不可用，请检查客户端是否完整。");
        } else if (normalDesktop()) {
            if (!m_worker->source)
                m_worker->source = std::make_unique<DesktopCapture>(DesktopCapture::Output::BorrowMapped);
            frame = m_worker->source->grab(error, includePointer, refresh);
            captured = true;
            backend = m_worker->source->backend() == DesktopCapture::Backend::Dxgi ?
                QStringLiteral("DXGI") : QStringLiteral("GDI");
        }
        // Never remove an encoded picture from a prediction chain. If a
        // slow grab straddled an input, replace it *before* encoding. Also
        // expire an abnormally old grab even without an input. A forced
        // refresh bypasses DXGI's unchanged result and is never discarded,
        // so a final static update survives and slow sources cannot starve.
        const auto age = grabbing.elapsed();
        const int budget = std::clamp(1000 / settings.fps, 12, 66);
        const bool superseded = m_worker->inputEpoch.load() != epoch;
        const bool expired = !refresh && !frame.isNull() && captured && error.isEmpty()
            && ((superseded && age >= budget) || age >= std::max(80, 2 * budget));
        if (expired) {
            m_worker->lastHeight = 0;
            m_worker->nextRefinement = -1;
            frame = {};
        } else if (!frame.isNull()) {
            m_worker->lastDisplayLimit = settings.displayLimit;
            m_worker->lastHeight = settings.height;
            m_worker->lastHevc = settings.hevc;
        }
        trace.captured = trace.us();
        auto packet = expired ? QByteArray{} :
            m_worker->encode(frame, settings, captured && !refresh && error.isEmpty(), mayRefine, epoch);
        bool fallback = false;
        if (settings.hevc) {
            constexpr auto prefix = sr::wire::HevcPrefix;
            if ((!frame.isNull() && packet.isEmpty()) ||
                packet.size() > wire::MaxJpeg - qsizetype(prefix.size())) {
                // Restart on the same picture. A static desktop might not
                // produce another update until the user moves the mouse.
                fallback = true;
                m_worker->encoder.reset();
                m_worker->lastHevc = false;
                auto avc = settings;
                avc.hevc = false;
                if (!frame.isNull()) packet = m_worker->encode(frame, avc, false, false, epoch);
                else {
                    packet.clear();
                    m_worker->lastHeight = 0;
                }
            } else if (!packet.isEmpty()) {
                packet.prepend(reinterpret_cast<const char *>(prefix.data()), prefix.size());
            }
        }
        const bool refinement = frame.isNull() && !packet.isEmpty();
        trace.done = trace.us();
        const auto codec = m_worker->encoder.backend();
        const bool text = m_worker->encoder.textDesktop();
        if (!frame.isNull() && packet.isEmpty()) error = tr("画面编码失败，请检查视频组件。");
        QMetaObject::invokeMethod(this, [this, generation, packet, error, backend, codec, result, binding, trace,
                                         refinement, text, expired, fallback, hevc = settings.hevc] {
            if (generation != m_generation) return;
            m_busy = false;
            // Encoding may finish after the console moves but before the WTS
            // notification is dispatched. Never forward that pending frame.
            if (result == DesktopAgent::Result::Detached ||
                !binding.canDeliverTo(m_binding, WTSGetActiveConsoleSessionId())) {
                m_session.group()->desktopState(true, true);
                return;
            }
            if (result == DesktopAgent::Result::Paused || (!m_worker->grab && !normalDesktop())) {
                m_confirmedLock = false;
                m_session.group()->desktopState(true, m_detached || m_suspended);
                return;
            }
            if (fallback) {
                m_session.m_hevcFailed = true;
                qCDebug(bridgeVideo) << "Hardware HEVC unavailable, using H.264";
            }
            // A rejection can overtake a worker job. Only the discarded
            // HEVC chain can depend on this picture, never the new AVC IDR.
            if (expired || (hevc && !fallback && !m_session.m_host.hevcNegotiated())) {
                m_deadline = m_clock.nsecsElapsed();
                scheduleCapture();
                return;
            }
            if (!backend.isEmpty() && m_window.property("captureBackend").toString() != backend)
                m_window.setProperty("captureBackend", backend);
            if (!error.isEmpty()) {
                if (m_switching) return;
                if (m_clock.elapsed() < m_captureGraceUntil) {
                    m_session.resetVideoContent();
                    QMetaObject::invokeMethod(m_worker, [worker = m_worker] {
                        worker->resetCapture();
                    });
                    m_schedule.start(150);
                    return;
                }
                return m_session.finish(error);
            }
            if (!packet.isEmpty()) {
                m_captureGraceUntil = 0;
                m_session.setBackend(codec);
                if (!refinement) m_session.m_textDesktop = text;
                qCDebug(bridgeVideo).nospace() << "capture seq=" << m_session.m_sentFrame + 1
                    << " worker_wait_us=" << trace.started << " grab_us=" << trace.captured - trace.started
                    << " encode_us=" << trace.done - trace.captured << " return_us=" << trace.us() - trace.done;
                m_session.deliverEncoded(packet, refinement);
            }
            if (generation == m_generation) scheduleCapture();
        });
    });
}

void Bridge::decode(const QByteArray &packet, bool hevc)
{
    const auto hardware = m_session.videoSettings().hardware;
    const bool gpu = hardware && m_view.gpuDevice();
    using Presentation = codec::VideoDecoder::Presentation;
    const auto presentation = m_view.window() == &m_window &&
        (!m_window.isVisible() || m_window.visibility() == QWindow::Minimized)
        ? Presentation::DeferSoftware : Presentation::Immediate;
    const auto frame = m_session.m_viewer.latestFrame();
    const auto revision = m_viewRevision;
    // Frame IDs are monotonic across sessions. This hint alone can never
    // discard a reference picture or cross the generation/revision fences.
    m_worker->latestReceived.store(frame, std::memory_order_relaxed);
    QMetaObject::invokeMethod(m_worker, [this, generation = m_generation, packet, hardware, gpu, frame, revision, hevc, presentation,
                                        trace = MediaTrace{m_session.m_traceReceived}]() mutable {
        trace.started = trace.us();
        auto &worker = *m_worker;
        if (!worker.displayClock.isValid()) worker.displayClock.start();
        const bool behind = worker.coalesce && worker.latestReceived.load(std::memory_order_relaxed) > frame;
        const auto skip = worker.display.skipSize(behind, worker.displayClock.elapsed());
        codec::DisplayFrame image;
        const bool ok = !(hevc && worker.rejectHevc) &&
            worker.decoder.decodeQueued(packet, gpu, hardware, skip, image, hevc, presentation);
        if (!ok && hevc && !worker.rejectHevc) {
            worker.rejectHevc = true;
            worker.decoder.reset();
            worker.display = {};
        }
        const bool converted = image.surface || !image.image.isNull();
        auto ticket = ok && worker.coalesce
            ? worker.display.complete(std::move(image), worker.displayClock.elapsed())
            : codec::DisplayQueue::Ticket{std::move(image), {}};
        trace.done = trace.us();
        const auto backend = worker.decoder.backend();
        QMetaObject::invokeMethod(this, [this, generation, ticket = std::move(ticket), ok, converted,
                                         backend, frame, revision, trace, hevc] {
            if (generation != m_generation) return;
            const auto image = ticket.claim();
            qCDebug(bridgeVideo).nospace() << "decode seq=" << frame
                << " worker_wait_us=" << trace.started << " decode_us=" << trace.done - trace.started
                << " rx_to_decode_us=" << trace.done << " return_us=" << trace.us() - trace.done
                << " ok=" << ok << " current=" << (revision == m_viewRevision)
                << " converted=" << converted << " ready=" << !image.isNull();
            if (!ok && hevc) {
                if (!m_session.m_hevcFailed) {
                    m_session.m_hevcFailed = true;
                    if (!m_session.send(wire::Type::VideoFallback)) return;
                }
                m_session.completeFrame(frame, false);
                return;
            }
            if (!ok) {
                m_session.finish(tr("收到无法解码的画面，已断开。"));
                return;
            }
            m_session.setBackend(backend);
            if (generation != m_generation) return;
            // A quick lock/unlock can cross two boundaries during one decode.
            // Retire that frame in order, but never put it back on the screen.
            if (revision == m_viewRevision && !image.isNull())
                m_view.presentFrame(image, frame, trace.timer);
            m_session.completeFrame(frame);
        });
    });
}
