// Android Hub channel. Exactly one signalling thread owns the socket and SSL*.
// OpenSSL also supplies TLS 1.3 and X25519 on Android 8 and 9.
#include <jni.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <array>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <memory>
#include <poll.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
struct Block {
    unsigned char data[32]{};
    ~Block() { OPENSSL_cleanse(data, sizeof data); }
    bool load(JNIEnv *env, jbyteArray bytes) {
        if (!bytes || env->GetArrayLength(bytes) != 32) return false;
        env->GetByteArrayRegion(bytes, 0, 32, reinterpret_cast<jbyte *>(data));
        return !env->ExceptionCheck();
    }
    jbyteArray copy(JNIEnv *env) const {
        auto bytes = env->NewByteArray(32);
        if (bytes) env->SetByteArrayRegion(bytes, 0, 32, reinterpret_cast<const jbyte *>(data));
        return bytes;
    }
};

// Return 1 on success, 0 on deadline, -1 on closed channel / error.
template<class Op>
int transfer(SSL *ssl, Clock::time_point deadline, Op op)
{
    for (;;) {
        ERR_clear_error();
        int result = op();
        if (result > 0) return 1;
        int error = SSL_get_error(ssl, result);
        if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) return -1;
        pollfd pfd{SSL_get_fd(ssl), short(error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT), 0};
        for (;;) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (ms <= 0) return 0;
            int n = poll(&pfd, 1, int(ms));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return n;
            if (!(pfd.revents & pfd.events)) return -1;
            break;
        }
    }
}
}

#define HUB_FN(name) Java_com_smartremote_lan_HubNative_##name
extern "C" {
JNIEXPORT jlong JNICALL HUB_FN(open)(JNIEnv *env, jobject, jint fd, jbyteArray expected)
{
    Block pin;
    if (!pin.load(env, expected) || fd < 0) return -1;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK)) return 0;
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
    if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) ||
        !SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION)) return 0;
    SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
    std::unique_ptr<SSL, decltype(&SSL_free)> ssl(SSL_new(ctx.get()), SSL_free);
    if (!ssl || SSL_set_fd(ssl.get(), fd) != 1 ||
        transfer(ssl.get(), Clock::now() + 8s, [&] { return SSL_connect(ssl.get()); }) != 1) return 0;
    // Like Windows, authenticate the exact leaf certificate rather than a public CA.
    // Never return a writable handle until both validity and fingerprint have passed.
    auto *cert = SSL_get0_peer_certificate(ssl.get());
    Block digest;
    unsigned n = 0;
    if (!cert || X509_cmp_current_time(X509_get0_notBefore(cert)) != -1 ||
        X509_cmp_current_time(X509_get0_notAfter(cert)) != 1 ||
        X509_digest(cert, EVP_sha256(), digest.data, &n) != 1 || n != 32 ||
        CRYPTO_memcmp(digest.data, pin.data, 32) != 0) return -1;
    return reinterpret_cast<jlong>(ssl.release());
}

JNIEXPORT jboolean JNICALL HUB_FN(write)(JNIEnv *env, jobject, jlong handle, jbyteArray bytes)
{
    auto *ssl = reinterpret_cast<SSL *>(handle);
    if (!ssl || !bytes) return false;
    const auto count = env->GetArrayLength(bytes);
    if (count <= 0 || count > 65536) return false;
    auto *data = env->GetByteArrayElements(bytes, nullptr);
    if (!data) return false;
    // SSL_MODE_ENABLE_PARTIAL_WRITE is off.
    int result = transfer(ssl, Clock::now() + 3s, [&] { return SSL_write(ssl, data, count); });
    env->ReleaseByteArrayElements(bytes, data, JNI_ABORT);
    return result == 1;
}

JNIEXPORT jint JNICALL HUB_FN(read)(JNIEnv *env, jobject, jlong handle, jbyteArray buffer)
{
    auto *ssl = reinterpret_cast<SSL *>(handle);
    std::array<jbyte, 8192> tmp;
    if (!ssl || !buffer || env->GetArrayLength(buffer) < int(tmp.size())) return -1;
    int n = 0;
    int result = transfer(ssl, Clock::now() + 100ms, [&] { return n = SSL_read(ssl, tmp.data(), tmp.size()); });
    if (result != 1) return result;
    env->SetByteArrayRegion(buffer, 0, n, tmp.data());
    OPENSSL_cleanse(tmp.data(), n);
    return n;
}

JNIEXPORT void JNICALL HUB_FN(close)(JNIEnv *, jobject, jlong handle)
{
    // This connection is never reused. Revocation waits for the loggedOut
    // response in the worker, even when the peer closes without close_notify.
    SSL_free(reinterpret_cast<SSL *>(handle));
}

// A null peer requests the local public key. Otherwise perform the same
// X25519 exchange as Profiles::sessionKey. EVP rejects all-zero results.
JNIEXPORT jbyteArray JNICALL HUB_FN(exchange)(JNIEnv *env, jobject, jbyteArray priv, jbyteArray peer)
{
    Block secret, pub, result;
    if (!secret.load(env, priv)) return nullptr;
    Key local(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, secret.data, 32), EVP_PKEY_free);
    if (!local) return nullptr;
    size_t n = 32;
    if (!peer) {
        if (EVP_PKEY_get_raw_public_key(local.get(), result.data, &n) != 1 || n != 32) return nullptr;
    } else {
        if (!pub.load(env, peer)) return nullptr;
        Key remote(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, pub.data, 32), EVP_PKEY_free);
        std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
            EVP_PKEY_CTX_new(local.get(), nullptr), EVP_PKEY_CTX_free);
        if (!remote || !ctx || EVP_PKEY_derive_init(ctx.get()) != 1 ||
            EVP_PKEY_derive_set_peer(ctx.get(), remote.get()) != 1 ||
            EVP_PKEY_derive(ctx.get(), result.data, &n) != 1 || n != 32) return nullptr;
    }
    return result.copy(env);
}
}
