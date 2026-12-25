#pragma once

#include "protocol.h"
#include <QPoint>
#include <QSet>
#include <array>
#include <functional>

class NativeInput final {
public:
    using Send = std::function<bool(const wire::Input &)>;
    using WindowAt = std::function<quintptr(int, int)>;
    using Command = std::function<bool(quintptr, int)>;
    explicit NativeInput(Send send = {}, WindowAt windowAt = {}, Command command = {});
    NativeInput(const NativeInput &) = delete;
    NativeInput &operator=(const NativeInput &) = delete;
    ~NativeInput() { release(); }
    enum class PanelAction { Forward, Dismiss, Ignore };
    PanelAction panelAction(const wire::Input &event) const;
    bool apply(const wire::Input &event);
    void release();
private:
    struct FramePress {
        quintptr window = 0;
        int command = 0;
        QPoint start;
        QPoint offset;
        int captionWidth = 0;
        bool dragging = false;
    };
    FramePress frameAt(const wire::Input &event) const;
    bool drag(FramePress &press, const wire::Input &event);
    bool retryReleases();
    bool m_native;
    Send m_send;
    WindowAt m_windowAt;
    Command m_command;
    std::array<FramePress, 4> m_framePress{}; // Indexed by wire button code (1..3).
    QSet<quint16> m_keys;
    QSet<quint8> m_buttons;
    QSet<quint8> m_pendingUps;
};
