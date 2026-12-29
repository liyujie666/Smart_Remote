#pragma once
#include <QImage>
#include <QJsonObject>
#include <QTimer>
#include <QVariantMap>
#include <functional>

// A device's wallpaper is read locally. Only a re-encoded, bounded thumbnail
// can enter the directory, never the path, a screenshot or original metadata.
class Wallpapers final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(QVariantMap images READ images NOTIFY imagesChanged)
public:
    using Source = std::function<QString()>;
    Wallpapers();
    static QString primaryWallpaper();
    static QByteArray thumbnail(const QString &file);
    static QImage decode(const QByteArray &jpeg);

    void configure(Source source, const QString &preferences = {});
    bool enabled() const { return m_enabled; }
    void setEnabled(bool value);
    QVariantMap images() const { return m_images; }
    void start(const QString &id, bool supported);
    void stop();
    void observe(const QVariantList &devices);
    void receive(const QString &id, const QByteArray &jpeg);
    void uploadFailed();
    void uploadSaved() { m_pending = false; publish(); }
    void refresh();
signals:
    void enabledChanged();
    void imagesChanged();
    void send(const QJsonObject &message);
    void warning(const QString &message);
private:
    void fetchNext();
    void publish();
    void setImage(const QString &id, const QByteArray &jpeg);
    Source m_source;
    QTimer m_scan, m_fetch;
    QString m_preferences, m_id, m_request, m_requestTag, m_stamp;
    QByteArray m_local;
    QVariantMap m_images; // Device id -> bounded JPEG. Only visible cards own decoded pixels.
    QMap<QString, QString> m_tags, m_loaded;
    bool m_enabled = true, m_supported = false, m_ready = false, m_reading = false;
    bool m_observed = false, m_pending = false;
    quint64 m_generation = 0;
};
