#pragma once

#include "protocol.h"
#include <QSet>
#include <array>
#include <functional>

class NativeInput final {
public:
    using Send = std::function<bool(const wire::Input &)>;
    using WindowAt = std::function<quintptr(int, int)>;
    explicit NativeInput(Send send = {}, WindowAt windowAt = {});
    NativeInput(const NativeInput &) = delete;
    NativeInput &operator=(const NativeInput &) = delete;
    ~NativeInput() { release(); }
    bool apply(const wire::Input &event);
    void release();
private:
    struct FramePress {
        quintptr window = 0;
        quint32 command = 0;
        bool operator==(const FramePress &) const = default;
    };
    FramePress frameAt(const wire::Input &event) const;
    Send m_send;
    WindowAt m_windowAt;
    std::array<FramePress, 4> m_framePress{}; // Indexed by wire button code (1..3).
    QSet<quint16> m_keys;
    QSet<quint8> m_buttons;
};
