#include "desktopview.h"
#include <QHoverEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QSGImageNode>
#include <QQuickWindow>
#include <algorithm>
#include <windows.h>

using wire::Input;

DesktopView::DesktopView(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton | Qt::MiddleButton);
    setAcceptHoverEvents(true);
    m_moveTimer.setSingleShot(true);
    m_moveTimer.setTimerType(Qt::PreciseTimer);
    m_moveTimer.setInterval(4);
    connect(&m_moveTimer, &QTimer::timeout, this, [this] {
        if (m_interactive && window() && window()->isActive()) emit userInput(m_move);
    });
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

void DesktopView::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    // A static desktop may produce no new frames after a fullscreen toggle.
    if (newGeometry.size() != oldGeometry.size()) update();
}

void DesktopView::present(const QImage &frame)
{
    const QSize old = m_image.size();
    m_image = frame;
    if (frame.size() != old) emit frameSizeChanged();
    update();
}

QRectF DesktopView::imageRect() const
{
    if (m_image.isNull() || width() <= 0 || height() <= 0) return {};
    QSizeF target = QSizeF(m_image.size()).scaled(width(), height(), Qt::KeepAspectRatio);
    return {(width() - target.width()) / 2, (height() - target.height()) / 2,
            target.width(), target.height()};
}

std::optional<QPoint> DesktopView::toDesktop(QPointF position, bool clamp) const
{
    const QRectF r = imageRect();
    if (r.isEmpty() || (!clamp && !r.contains(position))) return std::nullopt;
    auto axis = [](qreal offset, qreal span) {
        return qRound(65535.0 * std::clamp(offset / std::max(1.0, span - 1.0), 0.0, 1.0));
    };
    return QPoint(axis(position.x() - r.x(), r.width()), axis(position.y() - r.y(), r.height()));
}

QSGNode *DesktopView::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *)
{
    // Scale in the scene graph instead of repainting a window-sized image
    // into an extra CPU buffer for every received frame.
    auto *texture = m_image.isNull() ? nullptr :
        window()->createTextureFromImage(m_image, QQuickWindow::TextureIsOpaque);
    if (!texture) {
        delete oldNode;
        return nullptr;
    }
    auto *node = oldNode ? static_cast<QSGImageNode *>(oldNode) : window()->createImageNode();
    node->setOwnsTexture(true);
    node->setTexture(texture);
    node->setFiltering(QSGTexture::Linear);
    node->setRect(imageRect());
    return node;
}

void DesktopView::resetInput()
{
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
    if (!m_interactive || m_image.isNull()) { e->ignore(); return; }
    e->accept();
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
