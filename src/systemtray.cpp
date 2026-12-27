#include "systemtray.h"
#include "session.h"
#include <QCoreApplication>
#include <QEvent>
#include <QIcon>
#include <QPainter>
#include <QQuickWindow>
#include <windowsx.h>

namespace {
constexpr UINT TrayMessage = WM_APP + 1;
constexpr UINT RefreshMessage = WM_APP + 2;
constexpr UINT_PTR RetryTimer = 1;
constexpr wchar_t TrayClass[] = L"SmartRemote.NotificationArea";

enum MenuCommand { Show = 1, Hide, Exit };
}

SystemTray::SystemTray(Session &session, QQuickWindow &window, Notify notify)
    : m_session(session), m_window(window), m_notify(std::move(notify)),
      m_image(window.icon().pixmap(QSize(32, 32), 1.0).toImage())
{
    connect(this, &SystemTray::availabilityChanged, &window, [&window](bool available) {
        window.setProperty("trayAvailable", available);
    });
    connect(this, &SystemTray::showRequested, &window, [&window] {
        QMetaObject::invokeMethod(&window, "showFromTray");
    });
    connect(this, &SystemTray::hideRequested, &window, [this] {
        if (m_session.state() != Session::Authorizing)
            QMetaObject::invokeMethod(&m_window, "hideToTray");
    });
    connect(this, &SystemTray::exitRequested, &window, [&window] {
        QMetaObject::invokeMethod(&window, "requestAppExit");
    });
    const auto update = [this] {
        auto status = Ready;
        if (m_session.state() == Session::Authorizing) status = Authorizing;
        if (m_session.state() == Session::Sharing)
            status = m_session.controlAllowed() ? Controlled : Shared;
        if (m_session.state() == Session::Viewing) status = Viewing;
        if (m_status.exchange(status) != status) {
            if (const auto hwnd = m_handle.load()) PostMessageW(hwnd, RefreshMessage, 0, 0);
        }
    };
    connect(&session, &Session::stateChanged, this, update);
    update();
    QCoreApplication::instance()->installEventFilter(this);
    start();
}

SystemTray::~SystemTray()
{
    QCoreApplication::instance()->removeEventFilter(this);
    requestInterruption();
    if (const auto hwnd = m_handle.load()) {
        PostMessageW(hwnd, WM_CANCELMODE, 0, 0);
        PostMessageW(hwnd, WM_NULL, 0, 0);
    }
    wait();
}

bool SystemTray::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() == QEvent::Quit && object == QCoreApplication::instance()) {
        if (m_session.state() == Session::Sharing) {
            emit exitRequested();
            return true;
        }
        // Qt may close visible windows during quit. An approved update or
        // administrator restart must not be converted to a tray hide.
        m_window.setProperty("quitting", true);
    }
    return false;
}

const wchar_t *SystemTray::status() const
{
    switch (m_status.load()) {
    case Controlled: return L"Smart Remote · 本机正在被远程控制";
    case Shared: return L"Smart Remote · 本机正在共享屏幕";
    case Viewing: return L"Smart Remote · 已连接远程设备";
    case Authorizing: return L"Smart Remote · 等待本机授权";
    default: return L"Smart Remote";
    }
}

void SystemTray::refresh(HWND window)
{
    const auto state = m_status.load();
    m_data.hIcon = (state == Controlled || state == Shared) ? m_sharingIcon : m_icon;
    lstrcpynW(m_data.szTip, status(), int(std::size(m_data.szTip)));
    const bool previous = m_registered;
    if (m_registered && !m_notify(NIM_MODIFY, &m_data)) m_registered = false;
    if (!m_registered && m_notify(NIM_ADD, &m_data)) {
        m_data.uVersion = NOTIFYICON_VERSION_4;
        m_version4 = m_notify(NIM_SETVERSION, &m_data);
        m_registered = true;
        KillTimer(window, RetryTimer);
    }
    if (!m_registered) SetTimer(window, RetryTimer, 3000, nullptr);
    if (previous != m_registered) emit availabilityChanged(m_registered);
}

void SystemTray::menu(HWND window, POINT position)
{
    const auto popup = CreatePopupMenu();
    if (!popup) return;
    AppendMenuW(popup, MF_STRING | MF_DISABLED, 0, status());
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(popup, MF_STRING, Show, L"显示主窗口(&S)");
    AppendMenuW(popup, MF_STRING | (m_status.load() == Authorizing ? MF_GRAYED : 0),
                Hide, L"收起到托盘(&H)");
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(popup, MF_STRING, Exit, L"退出 Smart Remote(&X)");
    SetMenuDefaultItem(popup, Show, FALSE);
    if (position.x == -1 && position.y == -1) GetCursorPos(&position);
    SetForegroundWindow(window);
    const auto command = TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                          position.x, position.y, window, nullptr);
    DestroyMenu(popup);
    PostMessageW(window, WM_NULL, 0, 0);
    if (command == Show) emit showRequested();
    if (command == Hide) emit hideRequested();
    if (command == Exit) emit exitRequested();
}

LRESULT CALLBACK SystemTray::dispatch(HWND window, UINT message, WPARAM w, LPARAM l)
{
    auto *tray = reinterpret_cast<SystemTray *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!tray) return DefWindowProcW(window, message, w, l);
    if (message == TrayMessage) {
        // Version 4 sends keyboard-aware actions and screen coordinates.
        // Do not also open the menu for the preceding right-button release.
        const auto event = LOWORD(l);
        if (tray->m_version4) {
            if (HIWORD(l) != tray->m_data.uID) return 0;
            if (event == NIN_SELECT || event == NIN_KEYSELECT) emit tray->showRequested();
            if (event == WM_CONTEXTMENU) tray->menu(window, {GET_X_LPARAM(w), GET_Y_LPARAM(w)});
        } else if (w == tray->m_data.uID) {
            if (event == WM_LBUTTONUP) emit tray->showRequested();
            if (event == WM_RBUTTONUP) tray->menu(window, {-1, -1});
        }
        return 0;
    }
    if ((tray->m_taskbarCreated && message == tray->m_taskbarCreated) || message == RefreshMessage
        || (message == WM_TIMER && w == RetryTimer)) {
        tray->refresh(window);
        return 0;
    }
    if (message == WM_CLOSE) return 0;
    return DefWindowProcW(window, message, w, l);
}

void SystemTray::run()
{
    if (m_image.isNull()) return;
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = dispatch;
    wc.lpszClassName = TrayClass;
    if (!RegisterClassW(&wc)) return;
    // An invisible top-level window receives the shell's TaskbarCreated
    // broadcast when Explorer restarts, even if the main Qt window is hidden.
    const auto hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, TrayClass, L"", WS_POPUP,
                                     0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    if (hwnd) {
        m_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        m_icon = m_image.toHICON();
        QImage active = m_image;
        {
            QPainter painter(&active);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(QPen(Qt::white, 2));
            painter.setBrush(QColor("#e83e54"));
            painter.drawEllipse(QRectF(18, 18, 13, 13));
        }
        m_sharingIcon = active.toHICON();
        m_data.cbSize = sizeof(m_data);
        m_data.hWnd = hwnd;
        m_data.uID = 1;
        m_data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        m_data.uCallbackMessage = TrayMessage;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        m_handle.store(hwnd);
        if (m_icon && m_sharingIcon) refresh(hwnd);
        MSG msg{};
        while (!isInterruptionRequested() && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        m_handle.store(nullptr);
        if (m_registered) m_notify(NIM_DELETE, &m_data);
        DestroyWindow(hwnd);
        if (m_sharingIcon) DestroyIcon(m_sharingIcon);
        if (m_icon) DestroyIcon(m_icon);
    }
    UnregisterClassW(TrayClass, wc.hInstance);
}
