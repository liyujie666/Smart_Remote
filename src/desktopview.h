#pragma once

#include "protocol.h"
#include "video.h"
#include <QElapsedTimer>
#include <QImage>
#include <QQuickItem>
#include <QTimer>
#include <memory>

class DesktopView : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(bool interactive READ interactive WRITE setInteractive NOTIFY interactiveChanged)
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY frameSizeChanged)
public:
    explicit DesktopView(QQuickItem *parent = nullptr);
    ~DesktopView() override;
    bool interactive() const { return m_interactive; }
    void setInteractive(bool on);
    Q_INVOKABLE QSize physicalScreenSize(const QString &deviceName, QSize estimate) const;
    QSize frameSize() const { return m_frame.size(); }
    bool gpuDevice() const { return m_gpuReady && !m_gpuFailed; }
    void present(const QImage &frame, quint64 sequence = 0, QElapsedTimer received = {});
    void presentFrame(const codec::DisplayFrame &frame, quint64 sequence = 0, QElapsedTimer received = {});
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override;
    QRectF imageRect() const;
    std::optional<QPoint> toDesktop(QPointF position, bool clamp = false) const;
    Q_INVOKABLE void resetInput();
signals:
    void interactiveChanged();
    void frameSizeChanged();
    void displayFailed();
    void leaveFullScreenRequested();
    void shortcutCaptureFailed();
    void userInput(const wire::Input &event);
    void releaseRequested();
protected:
    void itemChange(ItemChange change, const ItemChangeData &data) override;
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
    friend class UiTests;
    struct Keyboard;
    std::unique_ptr<Keyboard> m_keyboard;
    quint64 m_inputRevision = 0;
    QMetaObject::Connection m_visibilityChanged, m_activeChanged;
    void watchWindow(QQuickWindow *window);
    void syncKeyboard();
    bool wantsKeyboard() const;
    void move(QPointF position);
    void button(QMouseEvent *e, bool down);
    void key(QKeyEvent *e, bool down);
    bool m_interactive = false;
    codec::DisplayFrame m_frame;
    quint64 m_revision = 0;
    bool m_gpuReady = false, m_gpuFailed = false;
    bool m_paintFailed = false;
    int m_gpuTimeouts = 0;
    const bool m_gpuEnabled = qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_GPU_DISPLAY") != 1;
    quint64 m_traceFrame = 0;
    QElapsedTimer m_traceReceived, m_lastTexture;
    Qt::MouseButtons m_buttons;
    QTimer m_moveTimer;
    wire::Input m_move;
};
