#pragma once
#include "directory.h"
#include "punch.h"
#include <QRandomGenerator>

// A port picked by listen(..., 0) is only available for TCP. Some Windows
// machines reserve parts of the dynamic port range separately for UDP.
inline bool listenTestHub(Directory &directory, PunchServer &punch, QHostAddress address)
{
    for (int attempt = 0; attempt < 16; ++attempt) {
        const auto port = quint16(QRandomGenerator::global()->bounded(20000, 45000));
        if (!directory.listen(address, port)) continue;
        if (punch.bind(address, port)) return true;
        directory.close();
    }
    qWarning() << "Could not reserve a shared TCP/UDP test port on" << address;
    return false;
}
