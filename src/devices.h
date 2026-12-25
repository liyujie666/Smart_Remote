#pragma once
#include <QObject>
#include <QVariantList>

// An address book, not a trust store. Selecting an entry never connects.
class Devices final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList entries READ entries NOTIFY changed)
public:
    explicit Devices(QString path = {});
    QVariantList entries() const { return m_entries; }
    Q_INVOKABLE QString save(int index, const QString &label, const QString &address, bool relay);
    Q_INVOKABLE QString remove(int index);
signals:
    void changed();
private:
    QString commit(const QVariantList &list);
    QString m_path;
    QVariantList m_entries;
};
