#pragma once

#include <QSize>
#include <QString>
#include <functional>
#include <memory>

struct _devicemodeW;

// Owns one temporary change to the host's primary display. Call from a
// single thread and restore at the end of the sharing session.
class DisplayMode final {
public:
    struct Backend {
        std::function<QString()> primary;
        std::function<bool(const QString &, quint32 index, _devicemodeW &)> read;
        std::function<long(const QString &, _devicemodeW &, quint32 flags)> change;
    };
    static Backend windowsBackend();
    DisplayMode();
    explicit DisplayMode(Backend backend);
    DisplayMode(const DisplayMode &) = delete;
    DisplayMode &operator=(const DisplayMode &) = delete;
    ~DisplayMode();

    QSize currentPixels() const;
    bool active() const { return bool(m_original); }
    bool apply(QSize physicalPixels, QString &error);
    bool restore(QString &error);

private:
    Backend m_backend;
    QString m_device;
    std::unique_ptr<_devicemodeW> m_original;
};
