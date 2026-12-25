#pragma once
#include <QSslCertificate>
#include <QSslKey>

// A self-signed server identity. The client pins its SHA-256 fingerprint.
struct Identity {
    QSslCertificate certificate;
    QSslKey key;
    bool open(const QString &path, bool allowCreate = true);
    QString pin() const;
};
