#include "identity.h"
#include <QDateTime>
#include <QFile>
#include <QCryptographicHash>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <memory>

namespace {
QByteArray generatePem()
{
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", size_t(3072)), EVP_PKEY_free);
    std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
    std::unique_ptr<BIO, decltype(&BIO_free)> pem(BIO_new(BIO_s_mem()), BIO_free);
    if (!key || !cert || !pem) return {};
    auto *name = X509_get_subject_name(cert.get());
    if (!name || X509_set_version(cert.get(), 2) != 1 ||
        ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1) != 1 ||
        !X509_gmtime_adj(X509_getm_notBefore(cert.get()), -300) ||
        !X509_gmtime_adj(X509_getm_notAfter(cert.get()), 5L * 365 * 86400) ||
        X509_set_pubkey(cert.get(), key.get()) != 1 ||
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
            reinterpret_cast<const unsigned char *>("Smart Remote Hub"), -1, -1, 0) != 1 ||
        X509_set_issuer_name(cert.get(), name) != 1 ||
        X509_sign(cert.get(), key.get(), EVP_sha256()) <= 0 ||
        PEM_write_bio_X509(pem.get(), cert.get()) != 1 ||
        PEM_write_bio_PrivateKey(pem.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1)
        return {};
    char *data = nullptr;
    const auto len = BIO_get_mem_data(pem.get(), &data);
    return QByteArray(data, len);
}
}

bool Identity::open(const QString &path, bool allowCreate)
{
    QFile file(path);
    if (!file.exists()) {
        if (!allowCreate) return false;
        auto pem = generatePem();
        if (pem.isEmpty() || !file.open(QIODevice::NewOnly | QIODevice::WriteOnly,
                                        QFile::ReadOwner | QFile::WriteOwner) ||
            file.write(pem) != pem.size() || !file.flush()) return false;
        file.close();
    }
    if (!file.open(QIODevice::ReadOnly) || file.size() > 32768) return false;
    const auto pem = file.readAll();
    certificate = QSslCertificate(pem);
    key = QSslKey(pem, QSsl::Rsa);
    const auto now = QDateTime::currentDateTimeUtc();
    if (certificate.isNull() || key.isNull() ||
        certificate.effectiveDate() > now || certificate.expiryDate() <= now) return false;

    std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.constData(), int(pem.size())), BIO_free);
    if (!bio) return false;
    std::unique_ptr<X509, decltype(&X509_free)> cert(
        PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), X509_free);
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> priv(
        PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr), EVP_PKEY_free);
    return cert && priv && X509_check_private_key(cert.get(), priv.get()) == 1;
}

QString Identity::pin() const
{
    return QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex());
}
