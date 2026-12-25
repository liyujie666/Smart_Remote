#pragma once

#include <QImage>
#include <memory>

// Construct, use and destroy on the same worker thread.
class DesktopCapture final {
public:
    DesktopCapture();
    ~DesktopCapture();
    enum class Backend { Unavailable, Dxgi, Gdi };
    Backend backend() const;
    // A null frame and an empty error indicate an unchanged desktop.
    QImage grab(QString &error);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
