#include "clipboardsync.h"
#include <QBuffer>
#include <QClipboard>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QImageReader>
#include <QMimeData>
#include <QRandomGenerator>
#include <QUrl>
#include <QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <utility>

namespace {
constexpr quint8 Text = 1, Image = 2;
constexpr quint32 MaxText = 1024 * 1024, MaxPng = 16 * 1024 * 1024;
constexpr int Prefix = sr::wire::ClipboardHeader;
constexpr int ChunkBytes = sr::wire::MaxClipboardChunk - Prefix;
const QString Private = QStringLiteral("application/x-smartremote-private");

bool supported(QSize size)
{
    return !size.isEmpty() && size.width() <= 8192 && size.height() <= 8192
        && qint64(size.width()) * size.height() <= 12000000;
}

// Avoid copying file lists/paths and respect common clipboard monitor and
// history exclusions. Only the visible plain text or raster image is sent.
bool excluded(const QMimeData &mime)
{
    for (const auto &format : mime.formats())
        if (format.contains(Private) || format.contains("ExcludeClipboardContentFromMonitorProcessing")
            || format.contains("CanIncludeInClipboardHistory") || format.contains("CanUploadToCloudClipboard")
            || format.contains("Clipboard Viewer Ignore") || format.contains("x-kde-passwordManagerHint"))
            return true;
    for (const auto &url : mime.urls()) if (url.isLocalFile()) return true;
    return false;
}

void publish(QMimeData *mime)
{
    // The marker also suppresses delayed change notifications from Windows.
    mime->setData(Private, "1");
    QGuiApplication::clipboard()->setMimeData(mime);
}

QByteArray encodePng(const QImage &image)
{
    const auto rgba = image.convertToFormat(QImage::Format_RGBA8888);
    if (rgba.isNull()) return {};
    // Only pixels, never EXIF, text, embedded profiles or other metadata.
    const QImage raster(rgba.constBits(), rgba.width(), rgba.height(), rgba.bytesPerLine(), rgba.format());
    QByteArray png;
    QBuffer out(&png);
    if (!out.open(QIODevice::WriteOnly) || !raster.save(&out, "PNG") || png.size() > MaxPng) return {};
    return png;
}

QImage decodePng(const QByteArray &png)
{
    // Only accept the 8-bit RGBA subset written above. Reject oversized
    // dimensions and optional compressed metadata before invoking libpng.
    if (png.size() < 45 || !png.startsWith("\x89PNG\r\n\x1a\n")
        || QByteArrayView(png).sliced(12, 4) != "IHDR" || png[24] != 8 || png[25] != 6) return {};
    for (qsizetype at = 8; at < png.size();) {
        if (png.size() - at < 12) return {};
        const auto len = qFromBigEndian<quint32>(png.constData() + at);
        const auto tag = QByteArrayView(png).sliced(at + 4, 4);
        if (len > png.size() - at - 12 ||
            (tag != "IHDR" && tag != "pHYs" && tag != "IDAT" && tag != "IEND")) return {};
        at += 12 + len;
    }
    QBuffer in;
    in.setData(png);
    if (!in.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&in, "png");
    reader.setAutoDetectImageFormat(false);
    if (!supported(reader.size())) return {};
    return reader.read();
}
}

ClipboardSync::ClipboardSync()
{
    m_read.setSingleShot(true);
    m_expire.setSingleShot(true);
    m_pace.setTimerType(Qt::PreciseTimer);
    connect(&m_read, &QTimer::timeout, this, &ClipboardSync::readLocal);
    connect(&m_expire, &QTimer::timeout, this, [this] { m_in = {}; });
    connect(&m_pace, &QTimer::timeout, this, &ClipboardSync::pump);
}

void ClipboardSync::setTransport(Send send, Writable writable)
{
    m_send = std::move(send);
    m_writable = std::move(writable);
}

void ClipboardSync::copyPrivate(const QString &text)
{
    auto *mime = new QMimeData;
    mime->setText(text);
    publish(mime);
}

void ClipboardSync::reset()
{
    ++m_revision;
    m_read.stop();
    m_pace.stop();
    m_expire.stop();
    m_in = m_out = {};
    m_nextImage = {};
}

void ClipboardSync::changeEpochs(quint32 local, quint32 peer)
{
    const bool wasActive = active();
    m_local = local;
    m_peer = peer;
    reset();
    if (wasActive == active()) return;
    if (active()) {
        // Never read the clipboard already present at grant or resume.
        m_changes = connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
            reset();
            m_read.start(0);
        });
    } else disconnect(m_changes);
    emit activeChanged();
}

void ClipboardSync::configure(bool negotiated, bool enabled)
{
    if (!negotiated) {
        if (m_local || m_peer) changeEpochs(0, 0);
        return;
    }
    enabled = enabled && qobject_cast<QGuiApplication *>(QCoreApplication::instance());
    if (bool(m_local) == enabled) return;
    quint32 epoch = 0;
    while (enabled && !epoch) epoch = QRandomGenerator::system()->generate();
    changeEpochs(epoch, m_peer);
    QByteArray state(4, Qt::Uninitialized);
    qToBigEndian(epoch, state.data());
    m_send(wire::Type::ClipboardState, state);
}

void ClipboardSync::readLocal()
{
    if (!active()) return;
    // OLE delayed rendering can re-enter the event loop. Check that the
    // grant and this particular clipboard change still own the result.
    const auto revision = m_revision;
    auto *clipboard = QGuiApplication::clipboard();
    if (QGuiApplication::platformName() == "windows" && clipboard->ownsClipboard()) return;
    const auto *mime = clipboard->mimeData();
    if (!mime || excluded(*mime) || revision != m_revision) return;
    if (mime->hasImage()) {
        auto image = clipboard->image();
        if (revision != m_revision) return;
        if (!supported(image.size())) return emit warning(tr("剪贴板图片过大或不可用，未同步。"));
        processImage(std::move(image), {});
    } else if (mime->hasText()) {
        const auto text = mime->text();
        if (revision != m_revision || text.isEmpty() || text.contains(QChar::Null)) return;
        auto data = text.toUtf8();
        if (data.size() > MaxText) return emit warning(tr("剪贴板文本超过 1 MiB，未同步。"));
        transmit(Text, std::move(data));
    }
}

void ClipboardSync::processImage(QImage pixels, QByteArray png)
{
    // A single worker plus one latest replacement bounds CPU and memory
    // even if either clipboard changes faster than PNG conversion.
    if (m_processing) {
        m_nextImage = [this, pixels, png] { processImage(pixels, png); };
        return;
    }
    m_processing = true;
    const bool encoding = !pixels.isNull();
    using Result = std::pair<QImage, QByteArray>;
    auto *task = new QFutureWatcher<Result>(this);
    connect(task, &QFutureWatcher<Result>::finished, this, [this, task, encoding, revision = m_revision] {
        m_processing = false;
        task->deleteLater();
        if (revision == m_revision && active()) {
            auto [image, data] = task->result();
            if (encoding) {
                if (!data.isEmpty()) transmit(Image, std::move(data));
                else emit warning(tr("剪贴板图片编码失败或超过 16 MiB，未同步。"));
            } else if (!image.isNull()) {
                auto *mime = new QMimeData;
                mime->setImageData(image);
                publish(mime);
            }
        }
        if (auto next = std::exchange(m_nextImage, {})) next();
    });
    task->setFuture(QtConcurrent::run([encoding, pixels, png]() -> Result {
        if (encoding) return {{}, encodePng(pixels)};
        return {decodePng(png), {}};
    }));
}

void ClipboardSync::transmit(quint8 format, QByteArray data)
{
    m_outFormat = format;
    m_out = std::move(data);
    m_offset = 0;
    m_pace.start(4);
    pump();
}

void ClipboardSync::pump()
{
    // Leave capacity for audio, input and frame ACKs on the same TLS link.
    for (int i = 0; i < 4 && active() && !m_out.isEmpty() && m_writable(); ++i) {
        const int count = std::min(ChunkBytes, int(m_out.size() - m_offset));
        QByteArray packet(Prefix, Qt::Uninitialized);
        qToBigEndian(m_peer, packet.data());
        packet[4] = char(m_outFormat);
        qToBigEndian(quint32(m_out.size()), packet.data() + 5);
        qToBigEndian(m_offset, packet.data() + 9);
        packet.append(m_out.constData() + m_offset, count);
        m_offset += count;
        if (m_offset == m_out.size()) {
            m_pace.stop();
            m_out = {};
        }
        if (!m_send(wire::Type::ClipboardChunk, packet)) return reset();
    }
}

bool ClipboardSync::receive(wire::Type type, QByteArrayView packet)
{
    if (!sr::wire::validSize(type, packet.size())) return false;
    if (type == wire::Type::ClipboardState) {
        changeEpochs(m_local, qFromBigEndian<quint32>(packet.data()));
        return true;
    }
    if (type != wire::Type::ClipboardChunk) return false;
    // Delayed chunks from a retired epoch must not cross a lock boundary.
    if (!active() || qFromBigEndian<quint32>(packet.data()) != m_local) return true;
    const auto format = quint8(packet[4]);
    const auto total = qFromBigEndian<quint32>(packet.data() + 5);
    const auto offset = qFromBigEndian<quint32>(packet.data() + 9);
    const auto body = packet.sliced(Prefix);
    if ((format != Text && format != Image) || total > (format == Text ? MaxText : MaxPng)
        || offset >= total || body.size() > total - offset) return false;
    if (!offset) {
        reset();
        m_total = total;
        m_inFormat = format;
    } else if (m_in.isEmpty()) {
        return true; // superseded locally or timed out
    } else if (format != m_inFormat || total != m_total || offset != m_in.size()) return false;
    m_in.append(body);
    if (m_in.size() < total) {
        m_expire.start(15000);
        return true;
    }
    m_expire.stop();
    auto data = std::exchange(m_in, {});
    if (format == Image) processImage({}, std::move(data));
    else {
        if (!data.isValidUtf8() || data.contains('\0')) return false;
        copyPrivate(QString::fromUtf8(data));
    }
    return true;
}
