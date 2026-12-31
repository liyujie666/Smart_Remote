#include <jni.h>
#include <sr/lan_viewer.h>
#include <memory>

// The Kotlin owner serializes all handle access on the main thread. The sole
// native callback thread attaches once, and detaches after the terminal event.
namespace {
struct Bridge {
    JavaVM *vm = nullptr;
    jobject listener = nullptr;
    jmethodID eventMethod = nullptr, frameMethod = nullptr, audioMethod = nullptr;
    sr_client *client = nullptr;
    uint64_t session = 0;
    JNIEnv *worker = nullptr;

    bool attach() { return worker || vm->AttachCurrentThread(&worker, nullptr) == JNI_OK; }

    bool check()
    {
        if (!worker->ExceptionCheck()) return true;
        worker->ExceptionClear();
        return false;
    }

    static void event(void *ctx, uint64_t id, int32_t kind, int32_t value)
    {
        auto &bridge = *static_cast<Bridge *>(ctx);
        if (!bridge.attach()) {
            sr_disconnect(bridge.client, id);
            return;
        }
        bridge.worker->CallVoidMethod(bridge.listener, bridge.eventMethod, kind, value);
        if (!bridge.check()) sr_disconnect(bridge.client, id);
        if (kind == SR_ENDED) {
            bridge.vm->DetachCurrentThread();
            bridge.worker = nullptr;
        }
    }

    static int32_t frame(void *ctx, uint64_t, uint64_t number, const uint8_t *data, uint32_t length)
    {
        auto &bridge = *static_cast<Bridge *>(ctx);
        auto *env = bridge.worker;
        if (!env) return 0;
        auto bytes = env->NewByteArray(jsize(length));
        if (!bridge.check() || !bytes) return 0;
        env->SetByteArrayRegion(bytes, 0, jsize(length), reinterpret_cast<const jbyte *>(data));
        const bool submitted = bridge.check() &&
            env->CallBooleanMethod(bridge.listener, bridge.frameMethod, jlong(number), bytes);
        env->DeleteLocalRef(bytes);
        return bridge.check() && submitted;
    }

    static void audio(void *ctx, uint64_t, const int16_t *data, uint32_t length)
    {
        auto &bridge = *static_cast<Bridge *>(ctx);
        auto *env = bridge.worker;
        if (!env) return;
        auto pcm = env->NewShortArray(jsize(length));
        if (!bridge.check() || !pcm) return;
        env->SetShortArrayRegion(pcm, 0, jsize(length), data);
        if (bridge.check()) env->CallVoidMethod(bridge.listener, bridge.audioMethod, pcm);
        env->DeleteLocalRef(pcm);
        bridge.check(); // An unavailable playback device must not end the desktop session.
    }

    void destroy(JNIEnv *env)
    {
        sr_destroy(client);
        if (listener) env->DeleteGlobalRef(listener);
    }
};

Bridge *get(jlong handle) { return reinterpret_cast<Bridge *>(handle); }

template<typename Connect>
jlong begin(JNIEnv *env, jobject self, Connect connect)
{
    std::unique_ptr<Bridge> bridge(new (std::nothrow) Bridge);
    if (!bridge || env->GetJavaVM(&bridge->vm) != JNI_OK) return 0;
    auto clazz = env->GetObjectClass(self);
    if (!clazz) return 0;
    bridge->eventMethod = env->GetMethodID(clazz, "event", "(II)V");
    if (!bridge->eventMethod) return 0;
    bridge->frameMethod = env->GetMethodID(clazz, "frame", "(J[B)Z");
    if (!bridge->frameMethod) return 0;
    bridge->audioMethod = env->GetMethodID(clazz, "audio", "([S)V");
    if (!bridge->audioMethod) return 0;
    bridge->listener = env->NewGlobalRef(self);
    if (!bridge->listener) return 0;
    const sr_callbacks cb{sizeof(sr_callbacks), SR_LAN_ABI, bridge.get(), Bridge::event, Bridge::frame};
    bridge->client = sr_create(&cb);
    sr_set_audio_sink(bridge->client, Bridge::audio);
    sr_enable_cursor_shape(bridge->client);
    bridge->session = connect(bridge->client);
    if (!bridge->session) {
        bridge->destroy(env);
        return 0;
    }
    return reinterpret_cast<jlong>(bridge.release());
}

struct Secret {
    jbyte bytes[64]{};
    ~Secret() { for (volatile jbyte &b : bytes) b = 0; }
};
}

#define JNI_METHOD(name) Java_com_smartremote_lan_NativeSession_##name
extern "C" {
JNIEXPORT jlong JNICALL JNI_METHOD(start)(JNIEnv *env, jobject self, jbyteArray ip, jbyteArray code)
{
    if (!ip || !code) return 0;
    const auto n = env->GetArrayLength(ip), m = env->GetArrayLength(code);
    if (n > 64 || m > 64) return 0;
    jbyte address[64]{};
    Secret key;
    env->GetByteArrayRegion(ip, 0, n, address);
    if (env->ExceptionCheck()) return 0;
    env->GetByteArrayRegion(code, 0, m, key.bytes);
    if (env->ExceptionCheck()) return 0;
    return begin(env, self, [&](sr_client *c) {
        return sr_connect_lan(c, reinterpret_cast<char *>(address), n, reinterpret_cast<char *>(key.bytes), m);
    });
}

JNIEXPORT jlong JNICALL JNI_METHOD(startRoute)(JNIEnv *env, jobject self, jstring ip, jint port,
                                              jbyteArray secret, jbyteArray token, jboolean punch)
{
    if (!ip || !secret || !token || port < 1 || port > 65535 || env->GetArrayLength(secret) != 32) return 0;
    const auto n = env->GetStringLength(ip), m = env->GetArrayLength(token);
    if (!n || n > 15 || env->GetStringUTFLength(ip) != n || (m != 0 && m != 32)) return 0;
    char address[16]{};
    Secret key, ticket;
    env->GetStringUTFRegion(ip, 0, n, address);
    if (env->ExceptionCheck()) return 0;
    env->GetByteArrayRegion(secret, 0, 32, key.bytes);
    if (env->ExceptionCheck()) return 0;
    if (m) env->GetByteArrayRegion(token, 0, m, ticket.bytes);
    if (env->ExceptionCheck()) return 0;
    return begin(env, self, [&](sr_client *c) {
        auto connect = punch ? sr_connect_punch : sr_connect_route;
        return connect(c, address, n, port, reinterpret_cast<uint8_t *>(key.bytes), 32,
                       reinterpret_cast<uint8_t *>(ticket.bytes), m);
    });
}

JNIEXPORT void JNICALL JNI_METHOD(commit)(JNIEnv *, jobject, jlong h)
{
    if (auto b = get(h)) sr_commit_route(b->client, b->session);
}

JNIEXPORT void JNICALL JNI_METHOD(stop)(JNIEnv *, jobject, jlong h)
{
    if (auto b = get(h)) sr_disconnect(b->client, b->session);
}

JNIEXPORT void JNICALL JNI_METHOD(destroy)(JNIEnv *env, jobject, jlong h)
{
    std::unique_ptr<Bridge> b(get(h));
    if (b) b->destroy(env);
}

JNIEXPORT void JNICALL JNI_METHOD(decoded)(JNIEnv *, jobject, jlong h, jlong id, jboolean ok)
{
    if (auto b = get(h)) sr_decoded(b->client, b->session, id, ok);
}

JNIEXPORT void JNICALL JNI_METHOD(pause)(JNIEnv *, jobject, jlong h, jboolean paused)
{
    if (auto b = get(h)) sr_pause_input(b->client, b->session, paused);
}

JNIEXPORT void JNICALL JNI_METHOD(release)(JNIEnv *, jobject, jlong h)
{
    if (auto b = get(h)) sr_release_input(b->client, b->session);
}

JNIEXPORT void JNICALL JNI_METHOD(limit)(JNIEnv *, jobject, jlong h, jint width, jint height)
{
    if (auto b = get(h)) sr_display_limit(b->client, b->session, width, height);
}

JNIEXPORT jboolean JNICALL JNI_METHOD(text)(JNIEnv *env, jobject, jlong h, jbyteArray data)
{
    auto b = get(h);
    if (!b || !data) return JNI_FALSE;
    const auto n = env->GetArrayLength(data);
    auto *bytes = env->GetByteArrayElements(data, nullptr);
    if (!bytes) return JNI_FALSE;
    const auto queued = sr_send_text(b->client, b->session, reinterpret_cast<const uint8_t *>(bytes), n);
    env->ReleaseByteArrayElements(data, bytes, JNI_ABORT);
    return queued != 0;
}

JNIEXPORT void JNICALL JNI_METHOD(input)(JNIEnv *, jobject, jlong h, jint action, jint code,
                                        jint x, jint y, jint value)
{
    if (auto b = get(h)) {
        if (action == 5 || action == 6)
            sr_send_key(b->client, b->session, action == 5, code, value);
        else sr_send_pointer(b->client, b->session, action, code, x, y, value);
    }
}
}
