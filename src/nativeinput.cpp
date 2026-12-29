#include "nativeinput.h"
#include "fullscreenkeys.h"
#include <utility>
#include <QString>
#include <vector>
#include <windows.h>
#include <dwmapi.h>

using wire::Input;
namespace {
constexpr int LocalMouseIdleMs = 500;
constexpr ULONG RemoteMouseTag = 0x53524d53; // SRMS, also fits RAWMOUSE::ulExtraInformation
constexpr struct {
    USHORT down, up;
    int vk;
    quint8 code;
} MouseButtons[] = {
    {RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP, VK_LBUTTON, 1},
    {RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP, VK_RBUTTON, 2},
    {RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP, VK_MBUTTON, 3},
    {RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP, VK_XBUTTON1, 0},
    {RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP, VK_XBUTTON2, 0},
};

bool sendNative(const Input &in, bool position = false)
{
    // SendInput inserts the batch without interleaving local or injected input.
    INPUT items[2]{};
    if (position) {
        items[0].type = INPUT_MOUSE;
        items[0].mi.dx = in.x;
        items[0].mi.dy = in.y;
        items[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
        items[0].mi.dwExtraInfo = RemoteMouseTag;
    }
    auto &item = items[position ? 1 : 0];
    if (in.action == Input::KeyDown || in.action == Input::KeyUp) {
        item.type = INPUT_KEYBOARD;
        item.ki.dwExtraInfo = RemoteKeyTag;
        item.ki.wVk = in.code;
        item.ki.wScan = WORD(MapVirtualKeyW(in.code, MAPVK_VK_TO_VSC));
        if (in.value) item.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        if (in.action == Input::KeyUp) item.ki.dwFlags |= KEYEVENTF_KEYUP;
    } else {
        item.type = INPUT_MOUSE;
        item.mi.dwExtraInfo = RemoteMouseTag;
        if (in.action == Input::Move) {
            item.mi.dx = in.x;
            item.mi.dy = in.y;
            item.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
        } else if (in.action == Input::Wheel) {
            item.mi.mouseData = DWORD(LONG(in.value));
            item.mi.dwFlags = MOUSEEVENTF_WHEEL;
        } else {
            constexpr DWORD down[] = {0, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN};
            constexpr DWORD up[] = {0, MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP};
            if (in.code < 1 || in.code > 3) return false;
            item.mi.dwFlags = (in.action == Input::Down ? down : up)[in.code];
        }
    }
    const UINT count = position ? 2 : 1;
    return SendInput(count, items, sizeof(INPUT)) == count;
}

QPoint pixel(const Input &in)
{
    return {int(qint64(in.x) * GetSystemMetrics(SM_CXSCREEN) / 65536),
            int(qint64(in.y) * GetSystemMetrics(SM_CYSCREEN) / 65536)};
}

bool ownWindow(HWND window)
{
    DWORD process = 0;
    return window && GetWindowThreadProcessId(window, &process) == GetCurrentThreadId()
        && process == GetCurrentProcessId() && IsWindowEnabled(window);
}

LRESULT frameHit(HWND window, QPoint point)
{
    // On a visible Windows 11 frame WM_NCHITTEST may use legacy button widths
    // and report HTCAPTION in the middle of the painted minimize/maximize
    // buttons. Ask the window for each visible button in screen pixels first.
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    if (IsWindowVisible(window) && !IsIconic(window) && (style & WS_SYSMENU)
        && (style & WS_CAPTION) == WS_CAPTION) {
        TITLEBARINFOEX bar{};
        bar.cbSize = sizeof(bar);
        SendMessageW(window, WM_GETTITLEBARINFOEX, 0, reinterpret_cast<LPARAM>(&bar));
        const POINT p{point.x(), point.y()};
        for (const auto index : {2, 3, 5}) {
            if (bar.rgstate[index] & STATE_SYSTEM_INVISIBLE || !PtInRect(&bar.rgrect[index], p)) continue;
            if (bar.rgstate[index] & STATE_SYSTEM_UNAVAILABLE) return HTNOWHERE;
            return index == 2 ? HTMINBUTTON : index == 3 ? HTMAXBUTTON : HTCLOSE;
        }
    }
    // Hidden windows and custom frames may have no usable button rectangles.
    const auto coords = MAKELPARAM(point.x(), point.y());
    const auto button = [](LRESULT hit) {
        return hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE;
    };
    LRESULT dwmHit = 0;
    if (DwmDefWindowProc(window, WM_NCHITTEST, 0, coords, &dwmHit) && button(dwmHit))
        return dwmHit;
    const auto hit = SendMessageW(window, WM_NCHITTEST, 0, coords);
    if ((hit == HTCAPTION || hit == HTCLIENT || hit == HTNOWHERE)
        && (style & WS_CAPTION) == WS_CAPTION) {
        const auto standard = DefWindowProcW(window, WM_NCHITTEST, 0, coords);
        if (button(standard) || standard == HTCAPTION) return standard;
    }
    return hit;
}

bool windowCommand(quintptr id, int command)
{
    const auto window = reinterpret_cast<HWND>(id);
    if (!ownWindow(window)) return false;
    switch (command) {
    case SC_MINIMIZE:
        ShowWindow(window, SW_MINIMIZE);
        return IsIconic(window);
    case SC_MAXIMIZE:
        ShowWindow(window, SW_MAXIMIZE);
        return IsZoomed(window);
    case SC_RESTORE:
        ShowWindow(window, SW_RESTORE);
        return !IsIconic(window) && !IsZoomed(window);
    case SC_CLOSE:
        // Let Qt handle the normal close/stop sequence after network dispatch.
        return PostMessageW(window, WM_CLOSE, 0, 0);
    default:
        return false;
    }
}
}

NativeInput::NativeInput(Send send, WindowAt windowAt, Command command)
    : m_native(!send), m_send(std::move(send)), m_windowAt(std::move(windowAt)),
      m_command(command ? std::move(command) : Command(windowCommand))
{
    if (m_native) {
        m_send = [](const Input &in) { return sendNative(in); };
        m_windowAt = [](int x, int y) {
            return reinterpret_cast<quintptr>(WindowFromPoint({x, y}));
        };
    }
}

NativeInput::FramePress NativeInput::frameAt(const Input &in) const
{
    if (!m_windowAt) return {};
    // Test the requested primary-screen pixel, never a previous cursor position
    // that Windows may still report while an injected move is in the queue.
    const auto point = pixel(in);
    const auto window = GetAncestor(reinterpret_cast<HWND>(m_windowAt(point.x(), point.y())), GA_ROOT);
    if (!ownWindow(window)) return {};
    const auto hit = frameHit(window, point);
    if (hit == HTCLIENT) return {};
    FramePress press;
    press.window = reinterpret_cast<quintptr>(window);
    // Do not enter native modal tracking loops on the network thread.
    if (in.code == 1) {
        const auto style = GetWindowLongPtrW(window, GWL_STYLE);
        if (hit == HTMINBUTTON && (style & WS_MINIMIZEBOX)) press.command = SC_MINIMIZE;
        if (hit == HTMAXBUTTON && (style & WS_MAXIMIZEBOX))
            press.command = IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE;
        if (hit == HTCLOSE && (style & WS_SYSMENU)) press.command = SC_CLOSE;
        RECT rect{};
        if (hit == HTCAPTION && GetWindowRect(window, &rect)) {
            press.start = point;
            press.offset = point - QPoint(rect.left, rect.top);
            press.captionWidth = rect.right - rect.left;
        }
    }
    return press;
}

bool NativeInput::drag(FramePress &press, const Input &in)
{
    const auto window = reinterpret_cast<HWND>(press.window);
    if (!ownWindow(window) || IsIconic(window)) return false;
    const auto point = pixel(in);
    if (!press.dragging) {
        const auto delta = point - press.start;
        if (qAbs(delta.x()) < GetSystemMetrics(SM_CXDRAG)
            && qAbs(delta.y()) < GetSystemMetrics(SM_CYDRAG)) return true;
        if (IsZoomed(window)) {
            if (!m_command(press.window, SC_RESTORE)) return false;
            RECT rect{};
            if (!GetWindowRect(window, &rect)) return false;
            // Keep the pointer at the same horizontal fraction of the restored caption.
            press.offset.rx() = MulDiv(press.offset.x(), rect.right - rect.left, press.captionWidth);
        }
        press.dragging = true;
    }
    const auto pos = point - press.offset;
    return SetWindowPos(window, HWND_TOP, pos.x(), pos.y(), 0, 0,
                        SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE;
}

bool NativeInput::retryReleases()
{
    for (auto i = m_pendingUps.begin(); i != m_pendingUps.end();) {
        if (m_send({Input::Up, *i})) i = m_pendingUps.erase(i);
        else ++i;
    }
    return m_pendingUps.isEmpty();
}

void NativeInput::observeMouse(const RAWMOUSE &mouse)
{
    if (mouse.ulExtraInformation == RemoteMouseTag) return;
    const auto flags = mouse.usButtonFlags;
    if (!flags && !mouse.lLastX && !mouse.lLastY && !(mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;

    m_localMouseUntil.setRemainingTime(LocalMouseIdleMs, Qt::PreciseTimer);
    for (const auto &button : MouseButtons) {
        if (!(flags & (button.down | button.up))) continue;
        if (flags & button.down) m_localButtons |= button.down;
        if (flags & button.up) m_localButtons &= ~button.down;
        // Windows has one shared button state. The physical press/release
        // takes ownership, so a synthetic up here would break a local drag.
        m_buttons.remove(button.code);
        m_pendingUps.remove(button.code);
    }
    // Cancel remote caption actions and end other remote drags in place,
    // even if the viewer never sends another packet. Leave the keyboard alone.
    releaseMouse();
}

void NativeInput::resetLocalMouse()
{
    m_localMouseUntil = {};
    m_localButtons = 0;
}

bool NativeInput::yieldToLocalMouse(const Input &in)
{
    if (in.action == Input::KeyDown || in.action == Input::KeyUp) return false;
    if (!m_localMouseUntil.hasExpired()) return true;
    if (m_native && m_localButtons) {
        // Recover from a missing raw up (e.g. an unplugged mouse). Only
        // inspect buttons previously pressed locally, never a remote down.
        for (const auto &button : MouseButtons)
            if ((m_localButtons & button.down) && !(GetAsyncKeyState(button.vk) & 0x8000))
                m_localButtons &= ~button.down;
    }
    return m_localButtons != 0;
}

NativeInput::PanelAction NativeInput::panelAction(const Input &in)
{
    if (yieldToLocalMouse(in)) return PanelAction::Ignore;
    // Releases are paired with previously accepted presses by apply(). Never
    // strand a drag or modifier just because the pointer crossed our window.
    if (in.action == Input::Move || in.action == Input::Up || in.action == Input::KeyUp)
        return PanelAction::Forward;
    if (m_windowAt) {
        const auto point = pixel(in);
        const auto target = in.action == Input::KeyDown ? GetForegroundWindow() :
            reinterpret_cast<HWND>(m_windowAt(point.x(), point.y()));
        DWORD process = 0;
        if (target && !GetCapture() && (target == GetDesktopWindow()
            || (GetWindowThreadProcessId(target, &process) && process != GetCurrentProcessId())))
            return PanelAction::Forward;
        const auto root = GetAncestor(target, GA_ROOT);
        if (in.action == Input::Down && ownWindow(root) && frameHit(root, point) != HTCLIENT)
            return PanelAction::Forward;
    }
    // Consume the click itself so it can never activate a file action or
    // another control that becomes visible underneath the dismissed dialog.
    if ((in.action == Input::Down && in.code == 1)
        || (in.action == Input::KeyDown && in.code == VK_ESCAPE)) return PanelAction::Dismiss;
    return PanelAction::Ignore;
}

bool NativeInput::applyText(const QString &text)
{
    // Respect injected test backends, and never deliver a line while a remote
    // modifier is held. Send both halves of surrogate pairs in the same batch.
    if (!m_native || !m_keys.isEmpty() || text.isEmpty() || text.size() > sr::wire::MaxTextBytes / 2)
        return false;
    std::vector<INPUT> events;
    events.reserve(text.size() * 2);
    for (const auto ch : text) {
        INPUT key{};
        key.type = INPUT_KEYBOARD;
        key.ki.dwExtraInfo = RemoteKeyTag;
        key.ki.wScan = ch.unicode();
        key.ki.dwFlags = KEYEVENTF_UNICODE;
        events.push_back(key);
        key.ki.dwFlags |= KEYEVENTF_KEYUP;
        events.push_back(key);
    }
    const auto count = UINT(events.size());
    return SendInput(count, events.data(), sizeof(INPUT)) == count;
}

bool NativeInput::apply(const Input &in)
{
    // A dropped mouse event is intentional, not a Windows permission error.
    if (yieldToLocalMouse(in)) return true;
    if (in.action == Input::KeyDown || in.action == Input::KeyUp) {
        const auto key = quint16(in.code | (in.value << 8));
        if (in.action == Input::KeyUp && !m_keys.contains(key)) return true;
        if (!m_send(in)) return false;
        if (in.action == Input::KeyDown) m_keys.insert(key);
        else m_keys.remove(key);
        return true;
    }
    // A rejected release (e.g. over an elevated app) must not turn the next
    // move into a drag. Keep keyboard navigation and other releases available.
    if (!m_pendingUps.isEmpty() && in.action != Input::Up && !retryReleases()) return false;
    if (in.action == Input::Move && m_framePress[1].captionWidth)
        return drag(m_framePress[1], in);
    if (in.action == Input::Down || in.action == Input::Up) {
        if (in.code < 1 || in.code > 3) return false;
        auto &pending = m_framePress[in.code];
        if (in.action == Input::Down) {
            if (pending.window || m_buttons.contains(in.code)) return true;
            // DefWindowProc can track a caption press on the very thread that
            // needs to receive the release over the network. Keep the pair here.
            pending = frameAt(in);
            if (pending.window) return true;
        } else if (pending.window) {
            auto press = std::exchange(pending, FramePress{});
            if (press.captionWidth) return drag(press, in);
            if (!press.command) return true;
            const auto end = frameAt(in);
            if (end.window != press.window || end.command != press.command) return true;
            return m_command(press.window, press.command);
        } else if (!m_buttons.contains(in.code)) {
            return !m_pendingUps.contains(in.code) || retryReleases();
        }
    }
    if (in.action == Input::Move) return m_send(in);
    bool positioned = true;
    bool sent;
    if (m_native) {
        sent = sendNative(in, true);
        if (!sent && in.action == Input::Up) {
            positioned = false;
            sent = m_send(in);
        }
    } else {
        positioned = m_send({Input::Move, 0, in.x, in.y});
        sent = (positioned || in.action == Input::Up) && m_send(in);
    }
    if (in.action == Input::Down && sent) m_buttons.insert(in.code);
    if (in.action == Input::Up) {
        m_buttons.remove(in.code);
        if (!sent) m_pendingUps.insert(in.code);
    }
    return positioned && sent;
}

void NativeInput::releaseMouse()
{
    m_framePress = {};
    m_pendingUps.unite(m_buttons);
    m_buttons.clear();
    retryReleases();
}

void NativeInput::release()
{
    // Never release keys or buttons for which this session didn't send a down.
    for (auto k : std::as_const(m_keys))
        m_send({Input::KeyUp, quint8(k), 0, 0, qint16(k >> 8)});
    m_keys.clear();
    releaseMouse();
}
