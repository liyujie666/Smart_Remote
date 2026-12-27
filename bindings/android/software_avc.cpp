#include <android/bitmap.h>
#include <jni.h>
#include <wels/codec_api.h>
#include <algorithm>
#include <cstdint>

// Only the video worker calls these functions. We never pass a Bitmap into Compose.
extern "C" {
JNIEXPORT jlong JNICALL Java_com_smartremote_lan_SoftwareAvc_create(JNIEnv *, jobject)
{
    ISVCDecoder *decoder = nullptr;
    if (WelsCreateDecoder(&decoder) || !decoder) return 0;
    SDecodingParam options{};
    options.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    options.eEcActiveIdc = ERROR_CON_DISABLE;
    if (decoder->Initialize(&options)) {
        WelsDestroyDecoder(decoder);
        return 0;
    }
    return reinterpret_cast<jlong>(decoder);
}

JNIEXPORT void JNICALL Java_com_smartremote_lan_SoftwareAvc_dispose(JNIEnv *, jobject, jlong ptr)
{
    auto decoder = reinterpret_cast<ISVCDecoder *>(ptr);
    decoder->Uninitialize();
    WelsDestroyDecoder(decoder);
}

JNIEXPORT jboolean JNICALL Java_com_smartremote_lan_SoftwareAvc_render(
    JNIEnv *env, jobject, jlong ptr, jbyteArray data, jobject bitmap)
{
    auto decoder = reinterpret_cast<ISVCDecoder *>(ptr);
    AndroidBitmapInfo out{};
    if (!decoder || AndroidBitmap_getInfo(env, bitmap, &out) != 0 ||
        out.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || out.stride < out.width * 4) return false;
    const auto length = env->GetArrayLength(data);
    auto input = env->GetByteArrayElements(data, nullptr);
    if (!input) return false;
    unsigned char *planes[3]{};
    SBufferInfo info{};
    auto result = decoder->DecodeFrameNoDelay(reinterpret_cast<const unsigned char *>(input),
                                              length, planes, &info);
    env->ReleaseByteArrayElements(data, input, JNI_ABORT);
    // A high-profile IDR can already be decoded but held for reordering.
    // Windows sends no B frames. Drain exactly one pending picture, never
    // invent future input to get the first (possibly only) picture.
    if (result == dsErrorFree && !info.iBufferStatus) {
        int pending = 0;
        decoder->GetOption(DECODER_OPTION_NUM_OF_FRAMES_REMAINING_IN_BUFFER, &pending);
        if (pending == 1) result = decoder->FlushFrame(planes, &info);
    }
    const auto &image = info.UsrData.sSystemBuffer;
    if (result != dsErrorFree || info.iBufferStatus != 1 || image.iFormat != videoFormatI420 ||
        !planes[0] || !planes[1] || !planes[2] ||
        image.iWidth != int(out.width) || image.iHeight != int(out.height) ||
        image.iStride[0] < image.iWidth || image.iStride[1] < (image.iWidth + 1) / 2) return false;

    void *pixels = nullptr;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return false;
    // Limited range I420 to RGBA. Native strides may exceed the cropped width.
    auto byte = [](int v) { return uint8_t(std::clamp((v + 128) >> 8, 0, 255)); };
    for (int y = 0; y < image.iHeight; ++y) {
        auto dst = static_cast<uint8_t *>(pixels) + y * out.stride;
        auto luma = planes[0] + y * image.iStride[0];
        auto u = planes[1] + (y / 2) * image.iStride[1];
        auto v = planes[2] + (y / 2) * image.iStride[1];
        for (int x = 0; x < image.iWidth; ++x) {
            const int a = 298 * (luma[x] - 16), b = u[x / 2] - 128, c = v[x / 2] - 128;
            *dst++ = byte(a + 409 * c);
            *dst++ = byte(a - 100 * b - 208 * c);
            *dst++ = byte(a + 516 * b);
            *dst++ = 255;
        }
    }
    return AndroidBitmap_unlockPixels(env, bitmap) == 0;
}
}
