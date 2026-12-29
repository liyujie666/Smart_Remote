#include "desktopview.h"
#include "gpuvideo.h"
#include <QHoverEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QSGImageNode>
#include <QQuickWindow>
#include <QtQuick/qsgtexture_platform.h>
#include <algorithm>
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include "fullscreenkeys.h"

using wire::Input;

namespace {
Q_LOGGING_CATEGORY(viewVideo, "smartremote.video", QtInfoMsg)

// Own the native target for exactly the lifetime of the Qt scene graph
// wrapper. A new scene graph (even for a static desktop) needs a new target.
struct ViewNode final : QSGNode {
    using Result = codec::GpuSurface::Result;
    QSGImageNode *image;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    quint64 revision = 0;

    explicit ViewNode(QQuickWindow *window) : image(window->createImageNode())
    {
        appendChildNode(image);
        image->setOwnsTexture(true);
        image->setFiltering(QSGTexture::Linear);
    }

    ~ViewNode() override
    {
        removeChildNode(image);
        delete image;
    }

    Result upload(QQuickWindow *window, ID3D11Device *device, codec::GpuSurface &surface)
    {
        if (!target || image->texture()->textureSize() != surface.size()) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = surface.size().width();
            desc.Height = surface.size().height();
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) return Result::Failed;
            auto *wrapper = QNativeInterface::QSGD3D11Texture::fromNative(
                texture.Get(), window, surface.size(), QQuickWindow::TextureIsOpaque);
            if (!wrapper) return Result::Failed;
            image->setTexture(wrapper);
            target = std::move(texture);
        }
        const auto result = surface.copyTo(target.Get());
        if (result == Result::Copied) image->markDirty(QSGNode::DirtyMaterial);
        return result;
    }
};
}

// Qt key events arrive after Windows has already handled Alt+Tab and
// registered shortcuts. Install only for the focused remote surface. Windows
// invokes the callback on the installing GUI thread, even for system keys.
struct DesktopView::Keyboard {
    static inline thread_local Keyboard *active = nullptr;
    DesktopView *view;
    HWND target;
    HHOOK hook = nullptr;
    FullscreenKeys keys;

    explicit Keyboard(DesktopView *owner)
        : view(owner), target(reinterpret_cast<HWND>(view->window()->winId()))
    {
        if (active || !target) return;
        hook = SetWindowsHookExW(WH_KEYBOARD_LL, callback, GetModuleHandleW(nullptr), 0);
        if (hook) active = this;
    }

    ~Keyboard()
    {
        if (!hook) return;
        active = nullptr;
        UnhookWindowsHookEx(hook);
    }

    bool focused() const
    {
        return GetForegroundWindow() == target && view->wantsKeyboard();
    }

    static LRESULT CALLBACK callback(int code, WPARAM message, LPARAM data)
    {
        if (code == HC_ACTION && active && active->focused()) {
            const auto &key = *reinterpret_cast<const KBDLLHOOKSTRUCT *>(data);
            const auto result = active->keys.process(key.vkCode, key.flags);
            if (result.route == FullscreenKeys::Suppress) return 1;
            if (result.route != FullscreenKeys::Local) {
                // Keep network dispatch and UI transitions out of the hook.
                // A release, lock, focus change or disconnect fences queued keys.
                auto *view = active->view;
                QMetaObject::invokeMethod(view, [view, revision = view->m_inputRevision, result] {
                    if (revision != view->m_inputRevision || !view->m_keyboard) return;
                    if (!view->m_keyboard->focused()) {
                        view->resetInput();
                        return;
                    }
                    if (result.route == FullscreenKeys::Leave) {
                        view->resetInput();
                        emit view->leaveFullScreenRequested();
                    } else {
                        emit view->userInput(result.input);
                    }
                }, Qt::QueuedConnection);
                return 1;
            }
        }
        return CallNextHookEx(nullptr, code, message, data);
    }
};

DesktopView::~DesktopView() = default;

DesktopView::DesktopView(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton | Qt::MiddleButton);
    setAcceptHoverEvents(true);
    m_moveTimer.setSingleShot(true);
    m_moveTimer.setTimerType(Qt::PreciseTimer);
    m_moveTimer.setInterval(4);
    connect(&m_moveTimer, &QTimer::timeout, this, [this] {
        if (m_interactive && !m_paintFailed && window() && window()->isActive()) emit userInput(m_move);
    });
    connect(this, &QQuickItem::windowChanged, this, &DesktopView::watchWindow);
    connect(this, &QQuickItem::activeFocusChanged, this, &DesktopView::syncKeyboard);
    connect(this, &QQuickItem::visibleChanged, this, &DesktopView::syncKeyboard);
    connect(this, &QQuickItem::enabledChanged, this, &DesktopView::syncKeyboard);
    connect(this, &DesktopView::interactiveChanged, this, &DesktopView::syncKeyboard);
    connect(this, &DesktopView::frameSizeChanged, this, &DesktopView::syncKeyboard);
    watchWindow(window());
}

void DesktopView::watchWindow(QQuickWindow *win)
{
    disconnect(m_visibilityChanged);
    disconnect(m_activeChanged);
    if (m_keyboard) {
        m_keyboard.reset();
        resetInput();
    }
    if (!win) return;
    m_visibilityChanged = connect(win, &QWindow::visibilityChanged, this, &DesktopView::syncKeyboard);
    m_activeChanged = connect(win, &QWindow::activeChanged, this, &DesktopView::syncKeyboard);
    syncKeyboard();
}

bool DesktopView::wantsKeyboard() const
{
    return m_interactive && !m_paintFailed && !m_frame.isNull() && isVisible() && isEnabled()
        && hasActiveFocus() && window() && window()->isActive()
        && window()->visibility() == QWindow::FullScreen;
}

void DesktopView::syncKeyboard()
{
    if (!wantsKeyboard()) {
        if (m_keyboard) {
            m_keyboard.reset();
            resetInput();
        }
        return;
    }
    if (m_keyboard || QGuiApplication::platformName() != "windows") return;
    // Finish any windowed key sequence before switching delivery paths.
    resetInput();
    if (!wantsKeyboard()) return;
    auto keyboard = std::make_unique<Keyboard>(this);
    if (keyboard->hook) m_keyboard = std::move(keyboard);
    else emit shortcutCaptureFailed();
}

void DesktopView::setInteractive(bool on)
{
    if (m_interactive == on) return;
    if (!on) resetInput();
    m_interactive = on;
    emit interactiveChanged();
}

QSize DesktopView::physicalScreenSize(const QString &deviceName, QSize estimate) const
{
    // DPI-rounded logical screen sizes can be one pixel off at e.g. 150%.
    // Windows needs the exact physical mode of the monitor containing the window.
    if (window() && window()->handle() && QGuiApplication::platformName() == "windows") {
        // Qt can expose a friendly monitor name instead of a Windows device path.
        const auto hwnd = reinterpret_cast<HWND>(window()->winId());
        const auto monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (monitor && GetMonitorInfoW(monitor, &info)) {
            DEVMODEW current{};
            current.dmSize = sizeof(current);
            if (EnumDisplaySettingsExW(info.szDevice, ENUM_CURRENT_SETTINGS, &current, 0))
                return {int(current.dmPelsWidth), int(current.dmPelsHeight)};
            return {int(info.rcMonitor.right - info.rcMonitor.left),
                    int(info.rcMonitor.bottom - info.rcMonitor.top)};
        }
    }
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!deviceName.isEmpty() && EnumDisplaySettingsW(deviceName.toStdWString().c_str(),
                                                     ENUM_CURRENT_SETTINGS, &mode))
        return {int(mode.dmPelsWidth), int(mode.dmPelsHeight)};
    return estimate;
}

void DesktopView::itemChange(ItemChange change, const ItemChangeData &data)
{
    QQuickItem::itemChange(change, data);
    if (change == ItemDevicePixelRatioHasChanged) update();
}

void DesktopView::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    // Moving the toolbar can change physical pixel alignment on a still frame.
    if (newGeometry != oldGeometry) update();
}

void DesktopView::present(const QImage &frame, quint64 sequence, QElapsedTimer received)
{
    presentFrame({frame, {}, {}}, sequence, received);
}

void DesktopView::presentFrame(const codec::DisplayFrame &frame, quint64 sequence, QElapsedTimer received)
{
    // updatePaintNode consumes this ticket only once, while Qt blocks the
    // GUI thread for scene graph synchronization. A resize may redraw it.
    if (m_traceFrame) {
        qCDebug(viewVideo).nospace() << (frame.isNull() ? "clear seq=" : "overwrite seq=") << m_traceFrame
            << " next=" << sequence << " rx_to_replace_us=" << m_traceReceived.nsecsElapsed() / 1000;
    }
    m_traceFrame = received.isValid() ? sequence : 0;
    m_traceReceived = received;
    if (!m_traceFrame) m_lastTexture.invalidate();
    const QSize old = frameSize();
    m_frame = frame;
    ++m_revision;
    if (frame.isNull()) {
        m_gpuFailed = m_paintFailed = false;
        m_gpuTimeouts = 0;
    }
    if (frame.size() != old) emit frameSizeChanged();
    update();
}

QRectF DesktopView::imageRect() const
{
    if (m_frame.isNull() || width() <= 0 || height() <= 0) return {};
    // A centered image with an odd number of spare pixels would land
    // halfway between texels. Snap only at native size, including at
    // fractional Windows DPI. Input and rendering share this rectangle.
    const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
    const QPointF origin = mapToScene(QPointF{}) * dpr;
    const QPoint end = (origin + QPointF(width(), height()) * dpr).toPoint();
    const QPoint spare = end - origin.toPoint() - QPoint(frameSize().width(), frameSize().height());
    if (std::min(spare.x(), spare.y()) == 0) {
        const QPoint start = origin.toPoint() + QPoint(spare.x() / 2, spare.y() / 2);
        return {(QPointF(start) - origin) / dpr, QSizeF(frameSize()) / dpr};
    }
    const QSizeF target = QSizeF(frameSize()).scaled(width(), height(), Qt::KeepAspectRatio);
    return {(width() - target.width()) / 2, (height() - target.height()) / 2,
            target.width(), target.height()};
}

std::optional<QPoint> DesktopView::toDesktop(QPointF position, bool clamp) const
{
    const QRectF r = imageRect();
    if (m_paintFailed || r.isEmpty() || (!clamp && !r.contains(position))) return std::nullopt;
    auto axis = [](qreal offset, qreal span) {
        return qRound(65535.0 * std::clamp(offset / std::max(1.0, span - 1.0), 0.0, 1.0));
    };
    return QPoint(axis(position.x() - r.x(), r.width()), axis(position.y() - r.y(), r.height()));
}

QSGNode *DesktopView::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *)
{
    const auto start = m_traceFrame ? m_traceReceived.nsecsElapsed() : 0;
    // Qt blocks the GUI thread during sync. Only the capability flag, never
    // a raw Qt device pointer, is dispatched to the media thread.
    auto *rhi = window()->rendererInterface();
    auto *device = m_gpuEnabled && rhi->graphicsApi() == QSGRendererInterface::Direct3D11
        ? static_cast<ID3D11Device *>(rhi->getResource(window(), QSGRendererInterface::DeviceResource))
        : nullptr;
    m_gpuReady = device != nullptr;
    if (m_frame.isNull()) {
        delete oldNode;
        return nullptr;
    }
    auto *node = oldNode ? static_cast<ViewNode *>(oldNode) : new ViewNode(window());
    if (node->revision != m_revision) {
        bool uploaded = false;
        if (m_frame.surface && gpuDevice()) {
            const auto result = node->upload(window(), device, *m_frame.surface);
            uploaded = result == ViewNode::Result::Copied;
            if (uploaded) m_gpuTimeouts = 0;
            if (result == ViewNode::Result::Failed ||
                (result == ViewNode::Result::Busy && ++m_gpuTimeouts >= 3)) {
                m_gpuFailed = true;
                qCWarning(viewVideo) << "D3D11 texture import unavailable, falling back to QImage";
            }
        }
        if (!uploaded) {
            const auto image = m_frame.toImage();
            auto *texture = image.isNull() ? nullptr :
                window()->createTextureFromImage(image, QQuickWindow::TextureIsOpaque);
            if (texture) {
                node->image->setTexture(texture);
                node->target.Reset();
                uploaded = true;
            }
        }
        if (uploaded) node->revision = m_revision;
    }
    if (node->revision != m_revision) {
        if (m_traceFrame) {
            qCDebug(viewVideo).nospace() << "texture_failed seq=" << m_traceFrame;
            m_traceFrame = 0;
        }
        // Even the fallback failed. Suppress blind input, retry a static
        // frame once, and never clear a newer frame or a different session.
        const bool retry = !m_paintFailed;
        m_paintFailed = true;
        QMetaObject::invokeMethod(this, [this, retry, revision = m_revision] {
            if (revision != m_revision || !m_paintFailed) return;
            resetInput();
            if (retry) update();
            else emit displayFailed();
        }, Qt::QueuedConnection);
        delete node;
        return nullptr;
    }
    m_paintFailed = false;
    node->image->setRect(imageRect());
    if (m_traceFrame) {
        // Scene graph submission only. No display swap or scanout is implied.
        QElapsedTimer submitted;
        submitted.start();
        const auto elapsed = m_traceReceived.durationTo(submitted).count();
        qCDebug(viewVideo).nospace() << "texture seq=" << m_traceFrame
            << " rx_to_texture_us=" << elapsed / 1000 << " texture_us=" << (elapsed - start) / 1000
            << " gap_us=" << (m_lastTexture.isValid() ? m_lastTexture.durationTo(submitted).count() / 1000 : -1);
        m_lastTexture = submitted;
        m_traceFrame = 0;
    }
    return node;
}

void DesktopView::resetInput()
{
    ++m_inputRevision;
    if (m_keyboard) m_keyboard->keys = {};
    m_moveTimer.stop();
    m_buttons = {};
    if (m_interactive) emit releaseRequested();
}

void DesktopView::move(QPointF position)
{
    if (!m_interactive) return;
    auto xy = toDesktop(position, m_buttons != Qt::NoButton);
    if (!xy) return;
    m_move = {Input::Move, 0, quint16(xy->x()), quint16(xy->y())};
    if (!m_moveTimer.isActive()) m_moveTimer.start();
}

void DesktopView::button(QMouseEvent *e, bool down)
{
    if (!m_interactive) return;
    const bool held = m_buttons.testFlag(e->button());
    if (down == held) return;
    const auto xy = toDesktop(e->position(), !down);
    if (!xy) { e->ignore(); return; }
    const quint8 code = e->button() == Qt::LeftButton ? 1 :
                        e->button() == Qt::RightButton ? 2 : 3;
    if (down) forceActiveFocus(Qt::MouseFocusReason);
    m_buttons.setFlag(e->button(), down);
    m_moveTimer.stop();
    emit userInput({down ? Input::Down : Input::Up, code, quint16(xy->x()), quint16(xy->y())});
    e->accept();
}

void DesktopView::mousePressEvent(QMouseEvent *e) { button(e, true); }
void DesktopView::mouseDoubleClickEvent(QMouseEvent *e) { button(e, true); }
void DesktopView::mouseReleaseEvent(QMouseEvent *e) { button(e, false); }
void DesktopView::mouseMoveEvent(QMouseEvent *e) { move(e->position()); }
void DesktopView::hoverMoveEvent(QHoverEvent *e) { move(e->position()); }
void DesktopView::mouseUngrabEvent()
{
    if (m_buttons != Qt::NoButton) resetInput();
}

void DesktopView::wheelEvent(QWheelEvent *e)
{
    if (!m_interactive) return;
    const auto xy = toDesktop(e->position());
    const int delta = std::clamp(e->angleDelta().y(), -2400, 2400);
    if (!xy || !delta) return;
    m_moveTimer.stop();
    emit userInput({Input::Wheel, 0, quint16(xy->x()), quint16(xy->y()), qint16(delta)});
    e->accept();
}

void DesktopView::key(QKeyEvent *e, bool down)
{
    if (!m_interactive || m_paintFailed || m_frame.isNull()) { e->ignore(); return; }
    e->accept();
    if (m_keyboard || ULONG_PTR(GetMessageExtraInfo()) == RemoteKeyTag) return;
    if (!down && e->isAutoRepeat()) return;
    const auto vk = e->nativeVirtualKey();
    if (vk < 8 || vk > 254) return;
    const bool extended = (e->nativeScanCode() & 0x100) != 0;
    emit userInput({down ? Input::KeyDown : Input::KeyUp, quint8(vk), 0, 0, qint16(extended)});
}

void DesktopView::keyPressEvent(QKeyEvent *e) { key(e, true); }
void DesktopView::keyReleaseEvent(QKeyEvent *e) { key(e, false); }

void DesktopView::focusOutEvent(QFocusEvent *e)
{
    resetInput();
    QQuickItem::focusOutEvent(e);
}

bool DesktopView::event(QEvent *e)
{
    if (m_interactive && e->type() == QEvent::ShortcutOverride) {
        e->accept();
        return true;
    }
    return QQuickItem::event(e);
}
