#include "wallpaper.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QPainter>
#include <QSettings>
#include <QtConcurrentRun>
#include <windows.h>
#include <shobjidl.h>

namespace {
constexpr int MaxJpeg = 40960;
const QSize CoverSize(640, 360);

bool localFile(const QString &file)
{
    if (file.size() < 4 || file[1] != ':' || (file[2] != '\\' && file[2] != '/')) return false;
    const auto drive = (file.left(2) + "\\").toStdWString();
    const auto type = GetDriveTypeW(drive.c_str());
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE;
}

QString tag(const QByteArray &jpeg)
{
    return jpeg.isEmpty() ? QString() :
        QString::fromLatin1(QCryptographicHash::hash(jpeg, QCryptographicHash::Sha256).toHex());
}

// Validate the envelope and dimensions before caching. Reading pixel data is
// deferred until a visible card needs it, with the same checks at decode time.
bool readCover(const QByteArray &jpeg, QImage *pixels = nullptr)
{
    if (jpeg.size() < 4 || jpeg.size() > MaxJpeg || !jpeg.startsWith("\xff\xd8") ||
        !jpeg.endsWith("\xff\xd9")) return false;
    QBuffer input;
    input.setData(jpeg);
    if (!input.open(QIODevice::ReadOnly)) return false;
    QImageReader reader(&input, "jpeg");
    reader.setAutoDetectImageFormat(false);
    if (reader.size() != CoverSize) return false;
    if (!pixels) return true;
    *pixels = reader.read();
    return pixels->size() == CoverSize;
}
}

QString Wallpapers::primaryWallpaper()
{
    // Multi-monitor desktops can have a different wallpaper on each display.
    // COM and image I/O run on a worker, never on the session event loop.
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IDesktopWallpaper *desktop = nullptr;
    QString file;
    if (SUCCEEDED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(&desktop)))) {
        UINT count = 0;
        desktop->GetMonitorDevicePathCount(&count);
        for (UINT i = 0; i < count && file.isEmpty(); ++i) {
            LPWSTR monitor = nullptr, path = nullptr;
            RECT rect{};
            if (SUCCEEDED(desktop->GetMonitorDevicePathAt(i, &monitor)) && monitor &&
                desktop->GetMonitorRECT(monitor, &rect) == S_OK && rect.left == 0 && rect.top == 0 &&
                desktop->GetWallpaper(monitor, &path) == S_OK && path)
                file = QString::fromWCharArray(path);
            CoTaskMemFree(path);
            CoTaskMemFree(monitor);
        }
        desktop->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    if (file.isEmpty()) {
        wchar_t path[32768]{};
        if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, DWORD(std::size(path)), path, 0))
            file = QString::fromWCharArray(path);
    }
    return file;
}

QByteArray Wallpapers::thumbnail(const QString &file)
{
    // Do not follow a desktop setting to a network share or URL.
    if (!localFile(file)) return {};
    const QFileInfo info(file);
    if (!info.isFile() || info.size() > 80 * 1024 * 1024) return {};
    QImageReader reader(file);
    reader.setDecideFormatFromContent(true);
    const auto format = reader.format();
    if (format != "jpeg" && format != "png" && format != "bmp" && format != "webp") return {};
    const QSize size = reader.size();
    if (size.isEmpty() || qint64(size.width()) * size.height() > 64000000) return {};
    reader.setAutoTransform(true);
    if (size.width() > 1920 || size.height() > 1920)
        reader.setScaledSize(size.scaled(1920, 1920, Qt::KeepAspectRatio));
    const QImage original = reader.read();
    if (original.isNull()) return {};
    QImage canvas(CoverSize, QImage::Format_RGB32);
    canvas.fill(Qt::black);
    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QSize frame = original.size().scaled(CoverSize, Qt::KeepAspectRatioByExpanding);
    painter.drawImage(QRect((canvas.width()-frame.width())/2, (canvas.height()-frame.height())/2,
                            frame.width(), frame.height()), original);
    painter.end();
    for (int quality : {86, 74, 60, 45, 30, 18, 10}) {
        QByteArray data;
        QBuffer output(&data);
        output.open(QIODevice::WriteOnly);
        if (!canvas.save(&output, "JPEG", quality)) return {};
        if (data.size() <= MaxJpeg) return data;
    }
    return {};
}

QImage Wallpapers::decode(const QByteArray &jpeg)
{
    QImage image;
    return readCover(jpeg, &image) ? image : QImage{};
}

Wallpapers::Wallpapers()
{
    m_scan.setInterval(45000);
    connect(&m_scan, &QTimer::timeout, this, &Wallpapers::refresh);
    // Pull only changed covers, one at a time. Even a full account (64 devices)
    // stays below the directory line, queue and per-connection rate limits.
    m_fetch.setSingleShot(true);
    m_fetch.setInterval(250);
    connect(&m_fetch, &QTimer::timeout, this, &Wallpapers::fetchNext);
}

void Wallpapers::configure(Source source, const QString &preferences)
{
    m_source = std::move(source);
    m_preferences = preferences;
    if (!preferences.isEmpty())
        m_enabled = QSettings(preferences, QSettings::IniFormat).value("shareWallpaper", true).toBool();
}

void Wallpapers::setEnabled(bool value)
{
    if (m_enabled == value) return;
    if (!m_preferences.isEmpty()) {
        QSettings settings(m_preferences, QSettings::IniFormat);
        settings.setValue("shareWallpaper", value);
        settings.sync();
        if (settings.status() != QSettings::NoError)
            emit warning(tr("壁纸偏好未能保存，本次设置仍生效。"));
    }
    m_enabled = value;
    ++m_generation;
    m_reading = false;
    emit enabledChanged();
    if (m_id.isEmpty()) return;
    if (value) {
        m_ready = false;
        m_scan.start();
        refresh();
    } else {
        m_scan.stop();
        m_local.clear();
        m_stamp.clear();
        m_ready = true;
        setImage(m_id, {});
        publish();
    }
}

void Wallpapers::start(const QString &id, bool supported)
{
    stop();
    m_id = id;
    m_supported = supported;
    if (!m_enabled) m_ready = true;
    else if (m_source) {
        m_scan.start();
        refresh();
    }
}

void Wallpapers::stop()
{
    ++m_generation;
    m_scan.stop();
    m_fetch.stop();
    m_ready = m_reading = m_observed = m_pending = m_supported = false;
    m_id.clear();
    m_local.clear();
    m_stamp.clear();
    m_tags.clear();
    m_loaded.clear();
    m_request.clear();
    m_requestTag.clear();
    m_images.clear();
    emit imagesChanged();
}

void Wallpapers::refresh()
{
    if (m_id.isEmpty() || !m_enabled || !m_source || m_reading) return;
    m_reading = true;
    using Scan = QPair<QString, QByteArray>;
    auto *watcher = new QFutureWatcher<Scan>(this);
    connect(watcher, &QFutureWatcher<Scan>::finished, this, [this, watcher, gen=m_generation] {
        watcher->deleteLater();
        if (gen != m_generation) return;
        m_reading = false;
        const auto [stamp, data] = watcher->result();
        m_stamp = data.isEmpty() ? QString() : stamp;
        if (!m_ready || data != m_local) {
            m_local = data;
            m_ready = true;
            setImage(m_id, data);
        }
        publish();
    });
    watcher->setFuture(QtConcurrent::run([source=m_source, previous=m_stamp, cached=m_local]() -> Scan {
        const auto file = source();
        if (!localFile(file)) return {};
        const QFileInfo info(file);
        const auto stamp = file + '|' + QString::number(info.size()) + '|' +
                           QString::number(info.lastModified().toMSecsSinceEpoch());
        return {stamp, stamp == previous ? cached : thumbnail(file)};
    }));
}

void Wallpapers::setImage(const QString &id, const QByteArray &jpeg)
{
    if (readCover(jpeg)) m_images[id] = jpeg;
    else if (!m_images.remove(id)) return;
    emit imagesChanged();
}

void Wallpapers::observe(const QVariantList &devices)
{
    if (!m_supported) return;
    m_tags.clear();
    for (const auto &v : devices) {
        const auto row = v.toMap();
        const QString id = row["id"].toString(), hash = row["cover"].toString();
        if (id.size() == 64 && hash.size() == 64) m_tags[id] = hash;
    }
    for (const auto &id : m_loaded.keys()) {
        if (m_loaded.value(id) == m_tags.value(id)) continue;
        m_loaded.remove(id);
        setImage(id, {});
    }
    m_observed = true;
    publish();
    fetchNext();
}

void Wallpapers::publish()
{
    if (!m_supported || !m_observed || !m_ready || m_pending || !m_source ||
        m_tags.value(m_id) == tag(m_local)) return;
    m_pending = true;
    emit send({{"op", "setCover"}, {"jpeg", QString::fromLatin1(m_local.toBase64())}});
}

void Wallpapers::uploadFailed()
{
    m_pending = false;
    emit warning(tr("壁纸同步失败，请检查账号服务。"));
}

void Wallpapers::fetchNext()
{
    if (!m_supported || !m_request.isEmpty() || m_fetch.isActive()) return;
    for (auto it = m_tags.cbegin(); it != m_tags.cend(); ++it) {
        if (it.key() == m_id || m_loaded.value(it.key()) == it.value()) continue;
        m_request = it.key();
        m_requestTag = it.value();
        emit send({{"op", "getCover"}, {"id", m_request}});
        return;
    }
}

void Wallpapers::receive(const QString &id, const QByteArray &jpeg)
{
    if (id.isEmpty() || m_request != id) return;
    m_request.clear();
    if (m_tags.value(id) == m_requestTag) {
        m_loaded[id] = m_requestTag;
        if (tag(jpeg) == m_requestTag) setImage(id, jpeg);
    }
    m_fetch.start();
}
