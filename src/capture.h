#pragma once

#include <QImage>
#include <memory>

// Construct, use and destroy on the same worker thread.
class DesktopCapture final {
public:
    // The desktop agent's shared-memory format requires tightly packed rows.
    enum class Output { Compact, BorrowMapped };
    explicit DesktopCapture(Output output = Output::Compact);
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

    // Borrowed pixels are valid only until the next grab or destruction.
    // BorrowMapped callers must honor bytesPerLine() even for RGB32.
    // A null frame and an empty error indicate an unchanged desktop.
    QImage grab(QString &error, bool includePointer, bool refresh);
private:
    const bool borrowMapped;
    struct Impl;
    std::unique_ptr<Impl> d;
};
