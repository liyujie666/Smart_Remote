#include "filetransfer.h"
#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QtEndian>
#include <algorithm>
#include <utility>

namespace {
constexpr int Header = 9; // opcode and a nonzero 64-bit transaction ID
constexpr int Chunk = 16 * 1024;
constexpr int Window = 8 * Chunk;
constexpr int ConsentMs = 60000;
constexpr int StallMs = 30000;

QByteArray number(quint64 value)
{
    QByteArray bytes(8, Qt::Uninitialized);
    qToBigEndian(value, bytes.data());
    return bytes;
}

bool localPath(const QUrl &url)
{
    if (!url.isLocalFile() || !url.host().isEmpty()) return false;
    const QString path = QDir::fromNativeSeparators(url.toLocalFile());
    return path.size() >= 3 && path[0].isLetter() && path.mid(1, 2) == ":/"
        && !path.mid(2).contains(':') && !path.contains(QChar::Null);
}

bool safeName(const QString &name)
{
    if (name.isEmpty() || name.size() > 255 || name != name.trimmed() || name.endsWith('.'))
        return false;
    const QString forbidden = QStringLiteral("<>:\"/\\|?*");
    for (const auto ch : name) {
        if (forbidden.contains(ch) || ch.category() == QChar::Other_Control
            || ch.category() == QChar::Other_Format || ch.category() == QChar::Separator_Line
            || ch.category() == QChar::Separator_Paragraph)
            return false;
    }
    // Windows also reserves these device names with extensions and with
    // whitespace before the first dot. Reject alternate data streams above.
    const auto stem = name.section('.', 0, 0).trimmed().toUpper();
    if (stem == "AUX" || stem == "CON" || stem == "PRN" || stem == "NUL"
        || stem == "CONIN$" || stem == "CONOUT$" || stem == "CLOCK$")
        return false;
    return !(stem.size() == 4 && (stem.startsWith("COM") || stem.startsWith("LPT"))
             && QStringLiteral("0123456789¹²³").contains(stem.back()));
}
}

FileTransfer::FileTransfer(QObject *parent) : QObject(parent)
{
    m_timeout.setSingleShot(true);
    m_pace.setTimerType(Qt::PreciseTimer);
    m_pace.setInterval(8);
    connect(&m_pace, &QTimer::timeout, this, &FileTransfer::pump);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        abortTransfer(tr("文件传输超时，已取消。"));
    });
}

void FileTransfer::setTransport(Send send, Writable writable)
{
    m_send = std::move(send);
    m_writable = std::move(writable);
}

void FileTransfer::setActive(bool active)
{
    if (active == m_active) return;
    m_active = active;
    setPanelOpen(false);
    m_name.clear();
    m_destination.clear();
    m_total = m_completed = 0;
    finish({});
    m_retired = 0;
}

void FileTransfer::setPanelOpen(bool open)
{
    open = m_active && open;
    if (open == m_panelOpen) return;
    m_panelOpen = open;
    if (!open) m_pickerOpen = false;
    emit inputBlockedChanged();
}

void FileTransfer::setPickerOpen(bool open)
{
    if (!m_panelOpen || m_pickerOpen == open) return;
    m_pickerOpen = open;
    if (open) emit pickerOpened();
}

bool FileTransfer::error(const QString &message)
{
    m_status = message;
    emit changed();
    return false;
}

void FileTransfer::finish(const QString &message)
{
    m_pace.stop();
    m_timeout.stop();
    m_temp.reset(); // Uncommitted temporary files are automatically removed.
    m_source.close();
    m_hash.reset();
    m_sent = 0;
    m_state = Idle;
    m_retired = std::exchange(m_id, 0);
    m_status = message;
    ++m_revision;
    emit changed();
}

void FileTransfer::abortTransfer(const QString &message)
{
    if (!busy()) return;
    const auto id = m_id;
    finish(message);
    writePacket(Cancel, id);
}

void FileTransfer::cancel()
{
    abortTransfer(pending() ? tr("已拒绝接收文件。") : tr("已取消文件传输。"));
}

bool FileTransfer::writePacket(Op op, quint64 id, QByteArrayView body)
{
    QByteArray packet(1, char(op));
    packet += number(id);
    packet.append(body.data(), body.size());
    if (m_active && m_send && m_send(packet)) return true;
    if (m_active && id == m_id) finish(tr("文件消息发送失败。"));
    return false;
}

bool FileTransfer::offer(const QUrl &file)
{
    if (!m_active || busy()) return false;
    m_name.clear();
    m_destination.clear();
    m_total = m_completed = 0;
    const QFileInfo info(file.toLocalFile());
    if (!localPath(file) || !safeName(info.fileName()) || !info.isFile() || info.isSymLink())
        return error(tr("请选择本机普通文件，检查文件名是否有效。"));
    m_source.setFileName(info.absoluteFilePath());
    if (!m_source.open(QIODevice::ReadOnly))
        return error(tr("无法读取文件，请检查权限或文件占用情况。"));
    const auto size = m_source.size();
    if (size < 0 || size > MaxBytes || m_source.isSequential()) {
        m_source.close();
        return error(tr("请选择不超过 2 GiB 的普通文件。"));
    }
    do { m_id = QRandomGenerator::system()->generate64(); }
    while (!m_id || m_id == m_retired);
    m_name = info.fileName();
    m_total = size;
    m_state = AwaitAccept;
    m_status = tr("等待对方选择保存位置，60 秒内未确认将取消。");
    ++m_revision;
    m_timeout.start(ConsentMs);
    emit changed();
    return writePacket(Offer, m_id, number(m_total) + m_name.toUtf8());
}

bool FileTransfer::receiveOffer(quint64 id, QByteArrayView body)
{
    if (body.size() < 9 || body.size() > 8 + 3 * 255 || id == m_id || id == m_retired)
        return false;
    const auto size = qFromBigEndian<quint64>(body.data());
    const auto bytes = body.sliced(8);
    const auto name = QString::fromUtf8(bytes);
    if (size > MaxBytes || bytes != name.toUtf8() || !safeName(name)) return false;
    if (busy()) return writePacket(Cancel, id); // Simultaneous offers.
    m_id = id;
    m_name = name;
    m_destination.clear();
    m_total = qint64(size);
    m_completed = 0;
    m_state = AwaitDecision;
    m_status = tr("对方想发送文件，请在 60 秒内选择保存位置。");
    ++m_revision;
    m_timeout.start(ConsentMs);
    emit changed();
    emit incoming();
    return true;
}

bool FileTransfer::accept(const QUrl &directory)
{
    if (!m_active || !pending()) return false;
    const QDir folder(directory.toLocalFile());
    if (!localPath(directory) || !folder.exists())
        return error(tr("请选择本机已有的文件夹。"));
    const auto target = folder.absoluteFilePath(m_name);
    if (QFileInfo::exists(target))
        return error(tr("已有同名文件，请重新选择文件夹。"));
    auto temp = std::make_unique<QTemporaryFile>(
        folder.absoluteFilePath(QStringLiteral(".SmartRemote-XXXXXX.part")));
    if (!temp->open()) return error(tr("无法在此文件夹创建文件，请重新选择。"));
    m_destination = target;
    m_temp = std::move(temp);
    m_state = Receiving;
    m_status = tr("正在接收，校验通过后将保存文件。");
    ++m_revision;
    m_timeout.start(StallMs);
    emit changed();
    return writePacket(Accept, m_id);
}

void FileTransfer::pump()
{
    if (m_state != Sending || m_sent - m_completed >= Window
        || (m_writable && !m_writable()))
        return;
    if (m_sent == m_total) {
        if (m_completed != m_total) return;
        if (m_source.size() != m_total) {
            abortTransfer(tr("源文件大小发生变化，已取消。"));
            return;
        }
        m_pace.stop();
        m_source.close();
        m_state = AwaitSaved;
        m_status = tr("对方正在校验并保存文件。");
        emit changed();
        writePacket(Digest, m_id, m_hash.result());
        return;
    }
    const auto count = std::min<qint64>(Chunk, m_total - m_sent);
    const auto data = m_source.read(count);
    if (data.size() != count) {
        abortTransfer(tr("文件读取失败，已取消。"));
        return;
    }
    m_hash.addData(data);
    m_sent += count;
    writePacket(Data, m_id, data);
}

bool FileTransfer::receive(QByteArrayView packet, bool refuseOffers)
{
    if (!m_active || packet.size() < Header || packet.size() > Header + Chunk) return false;
    const auto op = Op(quint8(packet[0]));
    const auto id = qFromBigEndian<quint64>(packet.data() + 1);
    const auto body = packet.sliced(Header);
    if (!id || op < Offer || op > Cancel) return false;
    if (op == Offer) return refuseOffers ? writePacket(Cancel, id) : receiveOffer(id, body);
    // Chunks and acknowledgements may already be in flight on local cancel.
    if (id == m_retired) return true;
    if (id != m_id) return false;
    switch (op) {
    case Accept:
        if (m_state != AwaitAccept || !body.isEmpty()) return false;
        m_state = Sending;
        m_status = tr("正在发送文件。");
        m_timeout.start(StallMs);
        m_pace.start();
        emit changed();
        return true;
    case Data:
        if (m_state != Receiving || body.isEmpty()
            || body.size() != std::min<qint64>(Chunk, m_total - m_completed))
            return false;
        if (m_temp->write(body.data(), body.size()) != body.size()) {
            abortTransfer(tr("写入失败，请检查剩余空间和权限。"));
            return true;
        }
        m_hash.addData(body);
        m_completed += body.size();
        m_timeout.start(StallMs);
        emit changed();
        return writePacket(Ack, id, number(m_completed));
    case Ack:
        if (m_state != Sending || body.size() != 8 || m_completed == m_sent
            || qFromBigEndian<quint64>(body.data()) != quint64(std::min(m_completed + Chunk, m_sent)))
            return false;
        m_completed = std::min(m_completed + Chunk, m_sent);
        m_timeout.start(StallMs);
        emit changed();
        return true;
    case Digest:
        if (m_state != Receiving || m_completed != m_total || body.size() != 32)
            return false;
        if (body != m_hash.resultView()) {
            abortTransfer(tr("文件校验失败，已丢弃临时文件。"));
            return true;
        }
        // Same-directory rename only after verification. QTemporaryFile::rename
        // refuses replacement even if a file appeared after the consent check.
        if (!m_temp->flush() || !m_temp->rename(m_destination)) {
            abortTransfer(tr("无法保存文件，请检查重名、磁盘空间和权限。"));
            return true;
        }
        m_temp->setAutoRemove(false);
        finish(tr("文件已保存，SHA-256 校验通过。"));
        return writePacket(Saved, id);
    case Saved:
        if (m_state != AwaitSaved || !body.isEmpty()) return false;
        finish(tr("发送完成，对方已校验并保存。"));
        return true;
    case Cancel:
        if (!body.isEmpty()) return false;
        finish(tr("对方拒绝或取消了本次传输。"));
        return true;
    default:
        return false;
    }
}
