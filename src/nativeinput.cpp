#include "nativeinput.h"
#include <utility>
#include <windows.h>
#include <dwmapi.h>

using wire::Input;
namespace {
bool sendNative(const Input &in, bool position = false)
{
    // SendInput inserts the batch without interleaving local or injected input.
    INPUT items[2]{};
    if (position) {
        items[0].type = INPUT_MOUSE;
        items[0].mi.dx = in.x;
        items[0].mi.dy = in.y;
        items[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    }
    auto &item = items[position ? 1 : 0];
    if (in.action == Input::KeyDown || in.action == Input::KeyUp) {
        item.type = INPUT_KEYBOARD;
        item.ki.wVk = in.code;
        item.ki.wScan = WORD(MapVirtualKeyW(in.code, MAPVK_VK_TO_VSC));
        if (in.value) item.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        if (in.action == Input::KeyUp) item.ki.dwFlags |= KEYEVENTF_KEYUP;
    } else {
        item.type = INPUT_MOUSE;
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
    // A toolkit can report HTCAPTION across all three buttons. Prefer DWM
    // and the standard Windows hit regions. WM_GETTITLEBARINFOEX can report
    // legacy, narrower buttons even on a Windows 11 frame.
    const auto coords = MAKELPARAM(point.x(), point.y());
    const auto button = [](LRESULT hit) {
        return hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE;
    };
    LRESULT dwmHit = 0;
    if (DwmDefWindowProc(window, WM_NCHITTEST, 0, coords, &dwmHit) && button(dwmHit))
        return dwmHit;
    const auto hit = SendMessageW(window, WM_NCHITTEST, 0, coords);
    if ((hit == HTCAPTION || hit == HTCLIENT || hit == HTNOWHERE)
        && (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) {
        const auto standard = DefWindowProcW(window, WM_NCHITTEST, 0, coords);
        if (button(standard) || standard == HTCAPTION) return standard;
    }
    return hit;
}

bool showWindow(quintptr id, int mode)
{
    const auto window = reinterpret_cast<HWND>(id);
    if (!ownWindow(window)) return false;
    ShowWindow(window, mode); // The return value reports the previous visibility.
    if (mode == SW_MINIMIZE) return IsIconic(window);
    if (mode == SW_MAXIMIZE) return IsZoomed(window);
    return !IsIconic(window) && !IsZoomed(window);
}
}

NativeInput::NativeInput(Send send, WindowAt windowAt, Show show)
    : m_native(!send), m_send(std::move(send)), m_windowAt(std::move(windowAt)),
      m_show(show ? std::move(show) : Show(showWindow))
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
    // Never enter our own native close, system-menu or move/size loops.
    if (in.code == 1) {
        const auto style = GetWindowLongPtrW(window, GWL_STYLE);
        if (hit == HTMINBUTTON && (style & WS_MINIMIZEBOX)) press.show = SW_MINIMIZE;
        if (hit == HTMAXBUTTON && (style & WS_MAXIMIZEBOX))
            press.show = IsZoomed(window) ? SW_RESTORE : SW_MAXIMIZE;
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
            if (!m_show(press.window, SW_RESTORE)) return false;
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

bool NativeInput::apply(const Input &in)
{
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
            if (!press.show) return true;
            const auto end = frameAt(in);
            if (end.window != press.window || end.show != press.show) return true;
            return m_show(press.window, press.show);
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

void NativeInput::release()
{
    m_framePress = {};
    // Never release keys or buttons for which this session didn't send a down.
    for (auto k : std::as_const(m_keys))
        m_send({Input::KeyUp, quint8(k), 0, 0, qint16(k >> 8)});
    m_pendingUps.unite(m_buttons);
    retryReleases();
    m_keys.clear();
    m_buttons.clear();
}
