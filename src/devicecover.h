#pragma once
#include "wallpaper.h"
#include <QPainter>
#include <QPainterPath>
#include <QQuickPaintedItem>

// QQuickItem::clip is rectangular. Paint the photograph and its rounded top
// edge together so the software renderer and the GPU have the same result.
class DeviceCover : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QVariant source READ source WRITE setSource NOTIFY imageChanged)
    Q_PROPERTY(QImage image READ image NOTIFY imageChanged)
    Q_PROPERTY(bool hasImage READ hasImage NOTIFY imageChanged)
public:
    using QQuickPaintedItem::QQuickPaintedItem;
    QVariant source() const { return m_jpeg; }
    QImage image() const { return m_image; }
    bool hasImage() const { return !m_image.isNull(); }
    void setSource(const QVariant &data)
    {
        // QML reevaluates every card's binding when any cover arrives.
        const auto jpeg = data.toByteArray();
        if (jpeg == m_jpeg) return;
        m_jpeg = jpeg;
        m_image = Wallpapers::decode(m_jpeg);
        update();
        emit imageChanged();
    }
    void paint(QPainter *painter) override
    {
        const auto bounds = boundingRect();
        if (bounds.isEmpty()) return;
        painter->setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        QPainterPath path;
        path.addRoundedRect(bounds.adjusted(0, 0, 0, 16), 16, 16);
        painter->setClipPath(path);
        if (m_image.isNull()) {
            QLinearGradient gradient(bounds.topLeft(), bounds.bottomRight());
            gradient.setColorAt(0, QColor("#e6eeff"));
            gradient.setColorAt(1, QColor("#dae4f4"));
            painter->fillRect(bounds, gradient);
            return;
        }
        QRectF target(QPointF(), QSizeF(m_image.size()).scaled(bounds.size(), Qt::KeepAspectRatioByExpanding));
        target.moveCenter(bounds.center());
        painter->drawImage(target, m_image);
    }
signals:
    void imageChanged();
private:
    QByteArray m_jpeg;
    QImage m_image;
};
