#pragma once

#include "protocol.h"
#include <bitset>
#include <windows.h>

// Tag our own SendInput events so a second viewer on the same desktop
// never sends them back through the ordinary Qt keyboard path.
inline constexpr ULONG_PTR RemoteKeyTag = 0x53524b42; // SRKB

// One instance per focused fullscreen interval. Keep only the currently
// pressed keys so a release belonging to a local press stays local.
class FullscreenKeys final {
public:
    enum Route { Local, Remote, Leave, Suppress };
    struct Decision {
        Route route;
        wire::Input input{};
    };

    Decision process(DWORD vk, DWORD flags = 0)
    {
        using wire::Input;
        if (vk < 8 || vk > 254 || (flags & LLKHF_INJECTED)) return {Local};
        const bool up = flags & LLKHF_UP;
        const bool extended = flags & LLKHF_EXTENDED;
        const auto id = vk | (extended << 8);
        if (m_leaving) return {Suppress};
        if (up && !m_held[id]) return {Local};
        if (!up && vk == VK_HOME && (pressed(VK_CONTROL) || pressed(VK_LCONTROL) || pressed(VK_RCONTROL))
            && (pressed(VK_MENU) || pressed(VK_LMENU) || pressed(VK_RMENU))) {
            m_leaving = true;
            return {Leave};
        }
        m_held[id] = !up;
        return {Remote, {up ? Input::KeyUp : Input::KeyDown, quint8(vk), 0, 0, qint16(extended)}};
    }
    bool held() const { return m_held.any(); }

private:
    bool pressed(int vk) const { return m_held[vk] || m_held[vk | 256]; }
    std::bitset<512> m_held;
    bool m_leaving = false;
};
