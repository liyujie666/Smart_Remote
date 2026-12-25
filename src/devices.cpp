#include "devices.h"
#include "relayprotocol.h"
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace {
QVariantMap record(QString label, QString address, bool viaRelay)
{
    label = label.trimmed();
    address = address.trimmed();
    if (label.isEmpty() || label.size() > 40) return {};
    for (const auto c : label)
        if (!c.isPrint()) return {};
    if (viaRelay) {
        const auto endpoint = relay::parse(address);
        if (!endpoint) return {};
        address = endpoint->display();
    } else {
        const QHostAddress ip(address);
        if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.toString() != address
                || (!ip.isPrivateUse() && !ip.isLinkLocal())) return {};
    }
    return {{"label", label}, {"address", address}, {"relay", viaRelay}};
}
}

Devices::Devices(QString path)
    : m_path(path.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
             + "/devices.json" : path)
{
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 128 * 1024) return;
    const auto entries = QJsonDocument::fromJson(file.readAll()).array();
    for (const auto &value : entries) {
        const auto item = value.toObject();
        const auto entry = record(item["label"].toString(), item["address"].toString(), item["relay"].toBool());
        if (!entry.isEmpty()) m_entries.append(entry);
        if (m_entries.size() == 64) break;
    }
}

QString Devices::commit(const QVariantList &list)
{
    QSaveFile file(m_path);
    const auto data = QJsonDocument(QJsonArray::fromVariantList(list)).toJson();
    if (!QDir().mkpath(QFileInfo(m_path).absolutePath()) || !file.open(QIODevice::WriteOnly)
            || file.write(data) != data.size() || !file.commit())
        return tr("无法写入本机设备列表");
    m_entries = list;
    emit changed();
    return {};
}

QString Devices::save(int index, const QString &label, const QString &address, bool viaRelay)
{
    const auto item = record(label, address, viaRelay);
    if (item.isEmpty()) return tr("请填写设备名称和有效的局域网或中继地址");
    auto list = m_entries;
    if (index < -1 || index >= list.size()) return tr("设备不存在");
    for (int i = 0; i < list.size(); ++i)
        if (i != index && list[i].toMap()["label"].toString().compare(label.trimmed(), Qt::CaseInsensitive) == 0)
            return tr("该设备名称已存在");
    if (index >= 0) list[index] = item;
    else if (list.size() < 64) list.append(item);
    else return tr("最多可保存 64 台设备");
    return commit(list);
}

QString Devices::remove(int index)
{
    auto list = m_entries;
    if (index < 0 || index >= list.size()) return tr("设备不存在");
    list.removeAt(index);
    return commit(list);
}
