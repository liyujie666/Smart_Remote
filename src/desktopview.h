#pragma once

#include "protocol.h"
#include <QImage>
#include <QQuickItem>
#include <QTimer>

class DesktopView : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(bool interactive READ interactive WRITE setInteractive NOTIFY interactiveChanged)
    Q_PROPERTY(bool stretch READ stretch WRITE setStretch NOTIFY stretchChanged)
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY frameSizeChanged)
public:
    explicit DesktopView(QQuickItem *parent = nullptr);
    bool interactive() const { return m_interactive; }
    void setInteractive(bool on);
    bool stretch() const { return m_stretch; }
    void setStretch(bool stretch);
    QSize frameSize() const { return m_image.size(); }
    void present(const QImage &frame);
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override;
    QRectF imageRect() const;
    std::optional<QPoint> toDesktop(QPointF position, bool clamp = false) const;
    Q_INVOKABLE void resetInput();
signals:
    void interactiveChanged();
    void stretchChanged();
    void frameSizeChanged();
    void userInput(const wire::Input &event);
    void releaseRequested();
protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void hoverMoveEvent(QHoverEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseUngrabEvent() override;
    void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void keyReleaseEvent(QKeyEvent *e) override;
    void focusOutEvent(QFocusEvent *e) override;
    bool event(QEvent *e) override;
private:
    void move(QPointF position);
    void button(QMouseEvent *e, bool down);
    void key(QKeyEvent *e, bool down);
    bool m_interactive = false;
    bool m_stretch = false;
    QImage m_image;
    Qt::MouseButtons m_buttons;
    QTimer m_moveTimer;
    wire::Input m_move;
};
