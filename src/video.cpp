#include "video.h"
#include "codec.h"
#include "mfencoder.h"
#include "protocol.h"
#include <QThread>
#include <algorithm>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace codec {
namespace {
bool annexB(QByteArrayView bytes)
{
    return bytes.size() > 4 && (bytes.startsWith(QByteArrayView("\0\0\1", 3))
        || bytes.startsWith(QByteArrayView("\0\0\0\1", 4)));
}

// Some Media Foundation encoders return the parameter sets separately.
bool hasParameterSets(QByteArrayView bytes)
{
    bool sps = false;
    qsizetype pos = 0;
    while ((pos = bytes.indexOf(QByteArrayView("\0\0\1", 3), pos)) >= 0) {
        pos += 3;
        if (pos >= bytes.size()) break;
        switch (bytes[pos] & 31) {
        case 7: sps = true; break;
        case 8: return sps;
        case 1:
        case 5: return false;
        }
    }
    return false;
}

struct Stream {
    AVCodecContext *context = nullptr;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    SwsContext *scale = nullptr;
    struct Conversion {
        int sourceWidth, sourceHeight, sourceFormat, width, height, format;
        bool operator==(const Conversion &) const = default;
    } current{};
    QString name;

    ~Stream()
    {
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&context);
        sws_freeContext(scale);
    }

    bool allocate(const AVCodec *codec)
    {
        if (!codec || !packet || !frame) return false;
        context = avcodec_alloc_context3(codec);
        return context != nullptr;
    }

    void close()
    {
        if (packet) av_packet_unref(packet);
        if (frame) av_frame_unref(frame);
        avcodec_free_context(&context);
        sws_freeContext(scale);
        scale = nullptr;
        name.clear();
    }

    // Pixel conversion can take longer than the video engine itself at 2K.
    // Split a frame into slices instead of queueing multiple frames.
    bool convert(const AVFrame *source, AVFrame *target)
    {
        const Conversion next{source->width, source->height, source->format,
                              target->width, target->height, target->format};
        if (!scale || current != next) {
            sws_freeContext(scale);
            scale = sws_alloc_context();
            if (!scale) return false;
            av_opt_set_int(scale, "sws_flags", SWS_FAST_BILINEAR, 0);
            av_opt_set_int(scale, "srcw", source->width, 0);
            av_opt_set_int(scale, "srch", source->height, 0);
            av_opt_set_int(scale, "src_format", source->format, 0);
            av_opt_set_int(scale, "dstw", target->width, 0);
            av_opt_set_int(scale, "dsth", target->height, 0);
            av_opt_set_int(scale, "dst_format", target->format, 0);
            const int threads = target->width * target->height >= 640 * 360 ?
                std::clamp(QThread::idealThreadCount(), 1, 4) : 1;
            av_opt_set_int(scale, "threads", threads, 0);
            if (sws_init_context(scale, nullptr, nullptr) < 0) {
                sws_freeContext(scale);
                scale = nullptr;
                return false;
            }
            current = next;
        }
        return sws_scale_frame(scale, target, source) >= 0;
    }
};

bool validDimensions(int width, int height)
{
    return width > 0 && height > 0 && std::max(width, height) <= MaxWidth
        && std::min(width, height) <= MaxHeight;
}

AVPixelFormat chooseFormat(AVCodecContext *ctx, const AVPixelFormat *formats)
{
    if (!validDimensions(ctx->width, ctx->height)) return AV_PIX_FMT_NONE;
    AVPixelFormat fallback = AV_PIX_FMT_NONE;
    for (; *formats != AV_PIX_FMT_NONE; ++formats) {
        if (*formats == AV_PIX_FMT_D3D11 && ctx->hw_device_ctx) return *formats;
        if (*formats == AV_PIX_FMT_YUV420P || *formats == AV_PIX_FMT_NV12) fallback = *formats;
    }
    return fallback;
}
}

struct VideoEncoder::Impl : Stream {
    enum class Path { Hardware, WindowsCpu, Software, Jpeg };
    Path path = Path::Jpeg;
    std::unique_ptr<MfCpuEncoder> cpu;
    VideoSettings settings;
    QSize size;
    qint64 sequence = 0;
    AVFrame *source = av_frame_alloc();
    ~Impl() { av_frame_free(&source); }

    bool matches(const VideoSettings &next, QSize dimensions) const
    {
        // Changing monitors or limits need not restart H.264 when both
        // requests yield the same encoded dimensions.
        return size == dimensions && settings.fps == next.fps && settings.bitrateKbps == next.bitrateKbps
            && settings.hardware == next.hardware && settings.jpegOnly == next.jpegOnly;
    }

    bool open(Path backend)
    {
        if (!source || !frame || !packet) return false;
        path = backend;
        sequence = 0;
        frame->format = AV_PIX_FMT_NV12;
        frame->width = size.width();
        frame->height = size.height();
        if (av_frame_get_buffer(frame, 32) < 0) return false;
        if (path == Path::WindowsCpu) {
            cpu = std::make_unique<MfCpuEncoder>();
            name = QStringLiteral("H.264 · CPU");
            return cpu->open(size, settings.fps, settings.bitrateKbps);
        }
        const bool hardware = path == Path::Hardware;
        // The Qt FFmpeg runtime includes h264_mf. A separately supplied
        // FFmpeg build can also provide a zero-delay software encoder.
        const auto *software = hardware ? nullptr : avcodec_find_encoder_by_name("libx264");
        if (!allocate(software ? software : avcodec_find_encoder_by_name("h264_mf"))) return false;
        context->width = size.width();
        context->height = size.height();
        context->time_base = {1, settings.fps};
        context->framerate = {settings.fps, 1};
        context->bit_rate = settings.bitrateKbps * 1000;
        context->rc_max_rate = context->bit_rate;
        context->rc_buffer_size = int(context->bit_rate / 4);
        context->pix_fmt = AV_PIX_FMT_NV12;
        context->gop_size = settings.fps * 2;
        context->max_b_frames = 0;
        context->flags |= AV_CODEC_FLAG_LOW_DELAY;
        if (software) {
            av_opt_set(context->priv_data, "preset", "ultrafast", 0);
            av_opt_set(context->priv_data, "tune", "zerolatency", 0);
        } else {
            if (av_opt_set_int(context->priv_data, "hw_encoding", hardware, 0) < 0) return false;
            av_opt_set(context->priv_data, "scenario", "display_remoting", 0);
            av_opt_set(context->priv_data, "rate_control", "cbr", 0);
        }
        if (avcodec_open2(context, context->codec, nullptr) < 0) return false;
        name = hardware ? QStringLiteral("H.264 · MF 硬编") : QStringLiteral("H.264 · CPU");
        return true;
    }

    QByteArray compress(const QImage &image)
    {
        const QImage bgra = image.format() == QImage::Format_RGB32 ? image :
            image.convertToFormat(QImage::Format_RGB32);
        if (bgra.isNull() || av_frame_make_writable(frame) < 0) return {};
        // The capture surface is borrowed only for this synchronous conversion.
        source->format = AV_PIX_FMT_BGRA;
        source->width = bgra.width();
        source->height = bgra.height();
        source->data[0] = const_cast<uint8_t *>(bgra.constBits());
        source->linesize[0] = int(bgra.bytesPerLine());
        source->buf[0] = av_buffer_create(source->data[0], bgra.sizeInBytes(),
            [](void *, uint8_t *) {}, nullptr, AV_BUFFER_FLAG_READONLY);
        const bool ok = source->buf[0] && convert(source, frame);
        av_frame_unref(source);
        if (!ok) return {};
        frame->pts = sequence++;
        if (cpu) {
            auto bytes = cpu->encode(frame->data[0], frame->linesize[0], frame->data[1], frame->linesize[1]);
            if (!annexB(bytes) || (sequence == 1 && !hasParameterSets(bytes))) return {};
            return bytes;
        }
        av_packet_unref(packet);
        // An encoder requiring future input would stall on a static desktop.
        // Reject delayed output, even on platforms reporting low-delay support.
        if (avcodec_send_frame(context, frame) < 0 || avcodec_receive_packet(context, packet) < 0
            || packet->size <= 0 || packet->size > wire::MaxJpeg) return {};
        const QByteArrayView bytes(reinterpret_cast<const char *>(packet->data), packet->size);
        if (!annexB(bytes)) return {};
        QByteArray result;
        if ((sequence == 1 || (packet->flags & AV_PKT_FLAG_KEY)) && !hasParameterSets(bytes)) {
            const QByteArrayView extra(reinterpret_cast<const char *>(context->extradata),
                                       context->extradata_size);
            if (!annexB(extra) || !hasParameterSets(extra) || extra.size() + bytes.size() > wire::MaxJpeg)
                return {};
            result.append(extra);
        }
        result.append(bytes);
        return result;
    }
};

VideoEncoder::VideoEncoder() = default;
VideoEncoder::~VideoEncoder() = default;
void VideoEncoder::reset() { d.reset(); }
QString VideoEncoder::backend() const { return d ? d->name : QString(); }

QByteArray VideoEncoder::encode(const QImage &frame, VideoSettings settings)
{
    if (frame.isNull()) return {};
    settings.height = std::clamp(settings.height, 360, MaxHeight);
    settings.fps = std::clamp(settings.fps, 1, 240);
    settings.bitrateKbps = std::clamp(settings.bitrateKbps, 128, 100000);
    const auto target = frameSize(frame.size(), settings.height, settings.displayLimit);
    const QSize even(target.width() & ~1, target.height() & ~1);
    using Path = Impl::Path;
    auto first = Path::Jpeg;
    if (!d || !d->matches(settings, even)) {
        d = std::make_unique<Impl>();
        d->settings = settings;
        d->size = even;
        if (!settings.jpegOnly && even.width() >= 64 && even.height() >= 64)
            first = settings.hardware ? Path::Hardware : Path::WindowsCpu;
    } else if (d->path != Path::Jpeg) {
        auto bytes = d->compress(frame);
        if (!bytes.isEmpty()) return bytes;
        // A device can stop producing packets mid-session. Start an
        // independent CPU stream before resorting to per-frame JPEG.
        if (d->path == Path::Hardware) first = Path::WindowsCpu;
        if (d->path == Path::WindowsCpu) first = Path::Software;
        d->cpu.reset();
        d->close();
    }
    for (auto candidate : {Path::Hardware, Path::WindowsCpu, Path::Software}) {
        if (candidate < first) continue;
        if (candidate == Path::WindowsCpu && avcodec_find_encoder_by_name("libx264")) continue;
        if (d->open(candidate)) {
            auto bytes = d->compress(frame);
            if (!bytes.isEmpty()) return bytes;
        }
        d->cpu.reset();
        d->close();
    }
    // JPEG quality tracks the per-pixel budget. This is not a hard bitrate
    // guarantee; the transport also limits the number of frames in flight.
    d->path = Path::Jpeg;
    d->name = QStringLiteral("JPEG · CPU");
    const double bpp = 1000.0 * settings.bitrateKbps / settings.fps /
                       std::max(1, target.width() * target.height());
    const int quality = int(std::clamp(30 + 370 * bpp, 35.0, 84.0));
    return codec::encode(frame, settings.height, quality, settings.displayLimit);
}

struct VideoDecoder::Impl : Stream {
    AVFrame *download = av_frame_alloc();
    QSize surfaceSize;
    AVBufferPool *rgbPool = nullptr;
    QSize rgbSize;

    ~Impl()
    {
        av_frame_free(&download);
        av_buffer_pool_uninit(&rgbPool);
    }

    bool open(bool hardware)
    {
        if (!download || !allocate(avcodec_find_decoder(AV_CODEC_ID_H264))) return false;
        context->flags |= AV_CODEC_FLAG_LOW_DELAY;
        // Slice workers share one picture. Frame threading would defer the
        // last decoded frame of an idle desktop until more input arrives.
        context->thread_type = FF_THREAD_SLICE;
        context->thread_count = hardware ? 1 : std::clamp(QThread::idealThreadCount() / 2, 1, 4);
        context->max_pixels = MaxWidth * MaxHeight;
        context->err_recognition = AV_EF_EXPLODE;
        context->get_format = chooseFormat;
        if (hardware)
            av_hwdevice_ctx_create(&context->hw_device_ctx, AV_HWDEVICE_TYPE_D3D11VA,
                                   nullptr, nullptr, 0);
        return avcodec_open2(context, context->codec, nullptr) >= 0;
    }

    QImage decompress(const QByteArray &bytes)
    {
        av_packet_unref(packet);
        if (av_new_packet(packet, int(bytes.size())) < 0) return {};
        // av_new_packet supplies FFmpeg's required zero padding at the end.
        std::memcpy(packet->data, bytes.constData(), bytes.size());
        if (avcodec_send_packet(context, packet) < 0 || avcodec_receive_frame(context, frame) < 0
            || frame->flags & AV_FRAME_FLAG_CORRUPT || frame->decode_error_flags
            || !validDimensions(frame->width, frame->height)) return {};
        const int w = frame->width, h = frame->height;
        const AVFrame *pixels = frame;
        if (frame->format == AV_PIX_FMT_D3D11) {
            if (!frame->hw_frames_ctx) return {};
            const auto *hw = reinterpret_cast<const AVHWFramesContext *>(frame->hw_frames_ctx->data);
            // D3D surfaces may be larger than the visible rectangle. Only
            // reuse the download buffer when both dimensions still match.
            const QSize allocated(hw->width, hw->height);
            if (allocated != surfaceSize || download->width != w || download->height != h
                || download->format != hw->sw_format || !av_frame_is_writable(download)) {
                av_frame_unref(download);
                surfaceSize = allocated;
            }
            if (av_hwframe_transfer_data(download, frame, 0) < 0) return {};
            pixels = download;
        }
        if (pixels->format != AV_PIX_FMT_NV12 && pixels->format != AV_PIX_FMT_YUV420P) return {};
        // Pool large RGB allocations across frames. The last QImage reference
        // returns its storage, even after the decoder is reset on disconnect.
        const int stride = (w * 4 + 63) & ~63;
        if (!rgbPool || rgbSize != QSize(w, h)) {
            av_buffer_pool_uninit(&rgbPool);
            rgbSize = QSize(w, h);
            rgbPool = av_buffer_pool_init(stride * h + 64, nullptr);
            if (!rgbPool) return {};
        }
        auto *rgb = av_frame_alloc();
        if (!rgb) return {};
        rgb->width = w;
        rgb->height = h;
        rgb->format = AV_PIX_FMT_BGRA;
        rgb->buf[0] = av_buffer_pool_get(rgbPool);
        rgb->linesize[0] = stride;
        rgb->data[0] = rgb->buf[0] ? rgb->buf[0]->data : nullptr;
        if (!rgb->data[0] || !convert(pixels, rgb)) {
            av_frame_free(&rgb);
            return {};
        }
        name = pixels == download ? QStringLiteral("H.264 · D3D11") : QStringLiteral("H.264 · CPU");
        return QImage(rgb->data[0], w, h, rgb->linesize[0], QImage::Format_RGB32,
            [](void *opaque) {
                auto *frame = static_cast<AVFrame *>(opaque);
                av_frame_free(&frame);
            }, rgb);
    }
};

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() = default;
void VideoDecoder::reset() { d.reset(); }
QString VideoDecoder::backend() const { return d ? d->name : QString(); }

QImage VideoDecoder::decode(const QByteArray &packet, bool hardware)
{
    if (packet.isEmpty() || packet.size() > wire::MaxJpeg) return {};
    if (!d) d = std::make_unique<Impl>();
    if (packet.startsWith("\xff\xd8")) {
        if (d->context) d->close();
        d->name = QStringLiteral("JPEG · CPU");
        return codec::decode(packet);
    }
    if (!annexB(packet) || (!d->context && !hasParameterSets(packet))) return {};
    if (d->context || d->open(hardware)) {
        auto image = d->decompress(packet);
        if (!image.isNull()) return image;
    }
    // D3D may fail even after opening the device. Restart in software only
    // from an independently decodable packet, never from a predicted frame.
    const bool retry = hardware && hasParameterSets(packet);
    d->close();
    if (retry && d->open(false)) {
        auto image = d->decompress(packet);
        if (!image.isNull()) return image;
    }
    reset();
    return {};
}
}
