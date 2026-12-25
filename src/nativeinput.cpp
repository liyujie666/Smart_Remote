#include "nativeinput.h"
#include <utility>
#include <windows.h>

using wire::Input;
namespace {
bool sendNative(const Input &in)
{
    INPUT item{};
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
    return SendInput(1, &item, sizeof(INPUT)) == 1;
}
}

NativeInput::NativeInput(Send send, WindowAt windowAt)
    : m_send(std::move(send)), m_windowAt(std::move(windowAt))
{
    if (!m_send) {
        m_send = sendNative;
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
    const int x = int(qint64(in.x) * GetSystemMetrics(SM_CXSCREEN) / 65536);
    const int y = int(qint64(in.y) * GetSystemMetrics(SM_CYSCREEN) / 65536);
    const auto window = GetAncestor(reinterpret_cast<HWND>(m_windowAt(x, y)), GA_ROOT);
    DWORD process = 0;
    if (!window || GetWindowThreadProcessId(window, &process) != GetCurrentThreadId()
        || process != GetCurrentProcessId()) return {};

    const auto hit = SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(x, y));
    if (hit == HTCLIENT) return {};
    FramePress press{reinterpret_cast<quintptr>(window)};
    // Never enter our own native close, system-menu or move/size loops.
    if (in.code == 1) {
        const auto style = GetWindowLongPtrW(window, GWL_STYLE);
        if (hit == HTMINBUTTON && (style & WS_MINIMIZEBOX)) press.command = SC_MINIMIZE;
        if (hit == HTMAXBUTTON && (style & WS_MAXIMIZEBOX))
            press.command = IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE;
    }
    return press;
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
            const auto press = std::exchange(pending, FramePress{});
            if (!press.command || frameAt(in) != press) return true;
            return PostMessageW(reinterpret_cast<HWND>(press.window), WM_SYSCOMMAND,
                                press.command, 0) != FALSE;
        } else if (!m_buttons.contains(in.code)) {
            return true;
        }
    }
    if (in.action != Input::Move && !m_send({Input::Move, 0, in.x, in.y})) return false;
    if (!m_send(in)) return false;
    if (in.action == Input::Down) m_buttons.insert(in.code);
    if (in.action == Input::Up) m_buttons.remove(in.code);
    return true;
}

void NativeInput::release()
{
    m_framePress = {};
    // Never release keys or buttons for which this session didn't send a down.
    for (auto k : std::as_const(m_keys))
        m_send({Input::KeyUp, quint8(k), 0, 0, qint16(k >> 8)});
    for (auto b : std::as_const(m_buttons)) m_send({Input::Up, b});
    m_keys.clear();
    m_buttons.clear();
}
