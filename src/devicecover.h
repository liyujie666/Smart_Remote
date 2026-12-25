#pragma once
#include <QPainter>
#include <QPainterPath>
#include <QQuickPaintedItem>

// QQuickItem::clip is rectangular. Paint the photograph and its rounded top
// edge together so the software renderer and the GPU have the same result.
class DeviceCover : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QVariant image READ image WRITE setImage NOTIFY imageChanged)
public:
    using QQuickPaintedItem::QQuickPaintedItem;
    QVariant image() const { return m_image; }
    void setImage(const QVariant &data)
    {
        const auto value = data.value<QImage>();
        if (value.cacheKey() == m_image.cacheKey()) return;
        m_image = value;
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
    QImage m_image;
};
