#include "videodatagram.h"
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QtEndian>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <cstdint>
#include <cstring>
#include <memory>

namespace {
constexpr int Counter = 8, Tag = 16;
static_assert(Counter + VideoDatagram::MaxPlain + Tag == Punch::MaxDatagramPayload);

// Wire payload: big-endian packet number, ciphertext, authentication tag.
// The receiver selects the direction locally. Prefixes are distinct from
// control, and the counter never wraps or rolls back after a failed write.
QByteArray transform(bool encrypt, const QByteArray &key, bool fromHost, quint64 number,
                     QByteArrayView input)
{
    const int size = int(input.size()) - (encrypt ? 0 : Tag);
    if (size < 1 || size > VideoDatagram::MaxPlain || key.size() != 32) return {};
    uchar nonce[12] = {'S', 'R', 'V', uchar(fromHost ? 'H' : 'V')};
    qToBigEndian(number, nonce + 4);
    using Context = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
    Context ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!ctx || EVP_CipherInit_ex(ctx.get(), EVP_chacha20_poly1305(), nullptr,
            reinterpret_cast<const uchar *>(key.constData()), nonce, encrypt) != 1) return {};
    if (!encrypt) {
        uchar tag[Tag];
        std::memcpy(tag, input.data() + size, Tag);
        if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_TAG, Tag, tag) != 1) return {};
    }
    const int offset = encrypt ? Counter : 0;
    QByteArray output(offset + size + Tag, Qt::Uninitialized);
    auto *dst = reinterpret_cast<uchar *>(output.data()) + offset;
    int written = 0, last = 0;
    if (EVP_CipherUpdate(ctx.get(), dst, &written, reinterpret_cast<const uchar *>(input.data()), size) != 1
        || EVP_CipherFinal_ex(ctx.get(), dst + written, &last) != 1 || written + last != size) return {};
    if (encrypt) {
        qToBigEndian(number, output.data());
        if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_GET_TAG, Tag, dst + size) != 1) return {};
    } else output.truncate(size);
    return output;
}
}

QByteArray VideoDatagram::newKey()
{
    QByteArray key(32, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<uchar *>(key.data()), 32) != 1) return {};
    return key;
}

VideoDatagram::~VideoDatagram() { stop(); }

bool VideoDatagram::start(Punch *transport, bool host, const QByteArray &key)
{
    if (!transport || !transport->readyForVideo(host) || key.size() != 32) return false;
    // Do not restart the packet counter under a previous key, even after
    // stop(). Retain only fingerprints, never past traffic keys.
    const auto id = QCryptographicHash::hash(key, QCryptographicHash::Sha256);
    if (m_usedKeys.contains(id)) return false;
    stop();
    // Domain-separate the video traffic key from other TLS-provisioned keys.
    m_key = QMessageAuthenticationCode::hash("SmartRemote/punch/1/video", key, QCryptographicHash::Sha256);
    if (m_key.size() != 32) return false;
    m_usedKeys.insert(id);
    m_host = host;
    m_transport = transport;
    m_connection = connect(transport, &Punch::videoDatagram, this, &VideoDatagram::receive);
    return true;
}

void VideoDatagram::stop()
{
    disconnect(m_connection);
    m_transport.clear();
    if (!m_key.isEmpty()) OPENSSL_cleanse(m_key.data(), size_t(m_key.size()));
    m_key.clear();
    m_packet = m_highest = 0;
    m_seen.reset();
}

bool VideoDatagram::send(const QByteArray &plain)
{
    if (!m_transport || plain.isEmpty() || plain.size() > MaxPlain || m_packet == UINT64_MAX) return false;
    const auto bytes = transform(true, m_key, m_host, ++m_packet, plain);
    return !bytes.isEmpty() && m_transport->sendVideo(bytes);
}

void VideoDatagram::receive(const QByteArray &bytes)
{
    if (!m_transport || bytes.size() <= Counter + Tag || bytes.size() > Punch::MaxDatagramPayload) return;
    const auto number = qFromBigEndian<quint64>(bytes.constData());
    if (!number) return;
    if (number <= m_highest) {
        const auto distance = m_highest - number;
        if (distance >= m_seen.size() || m_seen.test(size_t(distance))) return;
    }
    const auto plain = transform(false, m_key, !m_host, number, QByteArrayView(bytes).sliced(Counter));
    if (plain.isEmpty()) return;
    // Advance only after authentication. Mark before notifying a potentially
    // reentrant consumer, which may stop or replace the entire epoch.
    if (number > m_highest) {
        const auto advance = number - m_highest;
        if (advance >= m_seen.size()) m_seen.reset();
        else m_seen <<= size_t(advance);
        m_highest = number;
    }
    m_seen.set(size_t(m_highest - number));
    emit received(plain);
}
