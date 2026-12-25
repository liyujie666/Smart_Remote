#pragma once

#include <QImage>
#include <memory>

// Construct, use and destroy on the same worker thread.
class DesktopCapture final {
public:
    DesktopCapture();
    ~DesktopCapture();
    enum class Backend { Unavailable, Dxgi, Gdi };
    enum class PointerAction { Keep, Overlay, Recapture };
    Backend backend() const;

    // A DXGI frame without a separate pointer can already contain its pixels.
    // GDI supplies a clean desktop; only a view-only session adds an overlay.
    static constexpr PointerAction pointerAction(Backend source, bool includePointer, bool separatePointer)
    {
        if (source == Backend::Dxgi && !separatePointer)
            return includePointer ? PointerAction::Keep : PointerAction::Recapture;
        if (source == Backend::Unavailable || !includePointer) return PointerAction::Keep;
        return PointerAction::Overlay;
    }

    // A null frame and an empty error indicate an unchanged desktop.
    QImage grab(QString &error, bool includePointer, bool refresh);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
