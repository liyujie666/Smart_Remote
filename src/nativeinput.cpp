#include "nativeinput.h"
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

NativeInput::NativeInput(Send send) : m_send(send ? std::move(send) : Send(sendNative)) {}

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
    if (in.action == Input::Up && !m_buttons.contains(in.code)) return true;
    if (in.action != Input::Move && !m_send({Input::Move, 0, in.x, in.y})) return false;
    if (!m_send(in)) return false;
    if (in.action == Input::Down) m_buttons.insert(in.code);
    if (in.action == Input::Up) m_buttons.remove(in.code);
    return true;
}

void NativeInput::release()
{
    // Never release keys or buttons for which this session didn't send a down.
    for (auto k : std::as_const(m_keys))
        m_send({Input::KeyUp, quint8(k), 0, 0, qint16(k >> 8)});
    for (auto b : std::as_const(m_buttons)) m_send({Input::Up, b});
    m_keys.clear();
    m_buttons.clear();
}
