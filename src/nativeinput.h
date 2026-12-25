#pragma once

#include "protocol.h"
#include <QSet>
#include <functional>

class NativeInput final {
public:
    using Send = std::function<bool(const wire::Input &)>;
    explicit NativeInput(Send send = {});
    NativeInput(const NativeInput &) = delete;
    NativeInput &operator=(const NativeInput &) = delete;
    ~NativeInput() { release(); }
    bool apply(const wire::Input &event);
    void release();
private:
    Send m_send;
    QSet<quint16> m_keys;
    QSet<quint8> m_buttons;
};
