#include "video.h"
#include "codec.h"
#include "gpuvideo.h"
#include "hevc.h"
#include "mfencoder.h"
#include "protocol.h"
#include "screencontent.h"
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QThread>
#include <algorithm>
#include <cstring>
#include <d3d11.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace codec {
namespace {
Q_LOGGING_CATEGORY(videoLog, "smartremote.video", QtInfoMsg)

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

// A fresh decoder needs both parameter sets and an IDR. Android must not
// receive changed configuration on a predicted picture. Inspect only the
// access unit prefix, stopping at the first slice.
bool nativePicture(QByteArrayView bytes, bool first, bool &idr)
{
    idr = false;
    if (!annexB(bytes)) return false;
    bool sps = false, pps = false;
    qsizetype pos = 0;
    while ((pos = bytes.indexOf(QByteArrayView("\0\0\1", 3), pos)) >= 0) {
        pos += 3;
        if (pos + 1 >= bytes.size()) return false;
        switch (bytes[pos] & 31) {
        case 7:
            if (sps || pps) return false;
            sps = true;
            break;
        case 8:
            if (!sps || pps) return false;
            pps = true;
            break;
        case 1: return !first && !sps;
        case 5:
            idr = true;
            qCDebug(videoLog) << "IDR bytes" << bytes.size() << "initial" << first;
            return (sps && pps) || (!first && !sps);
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
    bool convert(const AVFrame *source, AVFrame *target, bool detail = false)
    {
        const Conversion next{source->width, source->height, source->format,
                              target->width, target->height, target->format};
        if (!scale || current != next) {
            sws_freeContext(scale);
            scale = sws_alloc_context();
            if (!scale) return false;
            // FAST_BILINEAR can blend adjacent columns even at 1:1. Preserve
            // the luma grid in both directions. When packing NV12, average
            // each 2x2 chroma cell without filtering across its boundaries.
            const bool native = source->width == target->width && source->height == target->height;
            const bool reduce = detail && source->width > target->width &&
                source->width <= 2 * target->width && source->height <= 2 * target->height;
            const int flags = native ? (target->format == AV_PIX_FMT_NV12 ? SWS_AREA : SWS_BILINEAR)
                                     : (reduce ? SWS_LANCZOS : SWS_FAST_BILINEAR);
            av_opt_set_int(scale, "sws_flags", flags, 0);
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
    return ctx->codec_id == AV_CODEC_ID_HEVC ? AV_PIX_FMT_NONE : fallback;
}
}

struct VideoEncoder::Impl : Stream {
    enum class Path { Hardware, FfmpegHardware, WindowsCpu, Software, Jpeg };
    Path path = Path::Jpeg;
    std::unique_ptr<MfEncoder> mf;
    QByteArray hevcSets;
    VideoSettings settings;
    QSize size;
    qint64 sequence = 0;
    int gop = 0, sinceIdr = 0;
    int initialBuffer = 0;
    int refinements = 0, refinementBytes = 0, groupExtras = 0;
    bool boosted = false;
    bool direct = false;
    const bool detail = qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_DETAIL") != 1;
    ScreenContent content;
    AVFrame *source = av_frame_alloc();
    ~Impl() { av_frame_free(&source); }

    int bufferFor(const VideoSettings &s) const
    {
        // Some MFTs keep the startup buffer through later bitrate cuts. Leave
        // headroom for the first downshift without restarting a 1080p stream.
        const bool adaptive = detail && s.adaptive && path == Path::Hardware;
        return hrdBytes(s.bitrateKbps, s.fps, s.textProfile ? 200 : 320,
                        adaptive ? 120000 : 150000);
    }

    bool configure(const VideoSettings &next, QSize dimensions, VideoEncoder &owner)
    {
        // Changing monitors or limits need not restart H.264 when both
        // requests yield the same encoded dimensions.
        if (size != dimensions || settings.hardware != next.hardware || settings.jpegOnly != next.jpegOnly ||
            settings.hevc != next.hevc)
            return false;
        // At the normal 1080p -> 720p transition a new stream would get a
        // much smaller HRD. Some hardware accepts a live buffer write but
        // still emits IDRs sized for the original rate. Reopen only on entry
        // to the retained text profile if that old buffer is oversized.
        if (next.textProfile && !settings.textProfile && path == Path::Hardware &&
            initialBuffer > bufferFor(next) * 3 / 2) return false;
        if (!boosted && settings.fps == next.fps && settings.bitrateKbps == next.bitrateKbps) {
            settings = next;
            return true;
        }
        if (!mf || !owner.m_liveRate) return false;
        const int buffer = owner.m_limitBursts ? bufferFor(next) : 0;
        if (mf->setRate(next.bitrateKbps, next.fps, buffer) != MfEncoder::RateChange::Applied) {
            ++owner.m_counts.rejectedRetunes;
            if (boosted) owner.m_refineFailed = true;
            qCDebug(videoLog) << "rate rejected" << name << next.fps << next.bitrateKbps;
            return false;
        }
        ++owner.m_counts.retunes;
        boosted = false;
        qCDebug(videoLog) << "rate applied" << name << next.fps << next.bitrateKbps;
        settings = next;
        return true;
    }

    void setLayout()
    {
        frame->format = AV_PIX_FMT_NV12;
        frame->width = size.width();
        frame->height = size.height();
    }

    bool open(Path backend, bool limitBursts)
    {
        if (!source || !frame || !packet) return false;
        path = backend;
        sequence = 0;
        gop = settings.fps * 2;
        initialBuffer = limitBursts ? bufferFor(settings) : 0;
        sinceIdr = 0;
        direct = false;
        if (path == Path::WindowsCpu || path == Path::Hardware) {
            mf = std::make_unique<MfEncoder>();
            name = settings.hevc ? QStringLiteral("H.265 · MF 硬编") :
                   path == Path::Hardware ? QStringLiteral("H.264 · MF 硬编") : QStringLiteral("H.264 · CPU");
            return mf->open(size, settings.fps, settings.bitrateKbps, path == Path::Hardware,
                            initialBuffer, settings.hevc);
        }
        setLayout();
        if (av_frame_get_buffer(frame, 32) < 0) return false;
        const bool hardware = path == Path::FfmpegHardware;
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
        // FFmpeg's MF wrapper passes this directly to ICodecAPI (bytes for
        // H.264). libx264 expects bits.
        context->rc_buffer_size = !software && limitBursts
            ? hrdBytes(settings.bitrateKbps, settings.fps) : int(context->bit_rate / 4);
        context->pix_fmt = AV_PIX_FMT_NV12;
        context->gop_size = gop;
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
        name = hardware ? QStringLiteral("H.264 · FFmpeg MF 硬编") : QStringLiteral("H.264 · CPU");
        return true;
    }

    QByteArray submitNative()
    {
        auto bytes = direct ? mf->encodeDirect()
                            : mf->encode(frame->data[0], frame->linesize[0], frame->data[1], frame->linesize[1]);
        bool idr = false;
        if (settings.hevc) {
            HevcPicture picture;
            if (!hevcPicture(bytes, picture) || (sequence == 1 && !picture.idr)) return {};
            idr = picture.idr;
            if (!picture.parameterSets.isEmpty()) {
                hevcSets = picture.parameterSets.toByteArray();
            } else if (idr) {
                // Some drivers only emit the parameter sets on startup.
                if (hevcSets.isEmpty() || hevcSets.size() + bytes.size() > wire::MaxJpeg) return {};
                bytes.insert(picture.afterAud, hevcSets);
            }
        } else if (!nativePicture(bytes, sequence == 1, idr)) return {};
        if (sequence == 1) qCDebug(videoLog) << "MF NV12" << (direct ? "direct" : "copy") << size;
        sinceIdr = idr ? 1 : sinceIdr + 1;
        if (idr) groupExtras = 0;
        return bytes;
    }

    bool convertPicture()
    {
        if (!convert(source, frame, detail)) return false;
        if (detail)
            content.process(frame->data[0], frame->width, frame->height, frame->linesize[0],
                            settings.bitrateKbps, settings.fps, source->width > frame->width);
        return true;
    }

    bool preparePicture()
    {
        if (mf) {
            const auto previous = content;
            const bool wasDirect = direct;
            direct = mf->writeDirect([this](uchar *data, int capacity) {
                // Borrow the locked MF buffer for this conversion only. The
                // sample (and any later refinement) owns the storage via COM.
                setLayout();
                frame->data[0] = data;
                frame->data[1] = data + frame->width * frame->height;
                frame->linesize[0] = frame->linesize[1] = frame->width;
                frame->buf[0] = av_buffer_create(data, capacity, [](void *, uint8_t *) {}, nullptr, 0);
                const bool ok = frame->buf[0] && convertPicture() && frame->data[0] == data;
                av_frame_unref(frame);
                return ok;
            });
            if (direct) return true;
            // Even a failed Unlock must not count the same picture twice.
            content = previous;
            if (wasDirect) qCDebug(videoLog) << "MF NV12 copy fallback" << size;
            if (!frame->buf[0]) {
                setLayout();
                if (av_frame_get_buffer(frame, 32) < 0) return false;
            }
        }
        return av_frame_make_writable(frame) >= 0 && convertPicture();
    }

    QByteArray compress(const QImage &image)
    {
        QElapsedTimer timer;
        if (videoLog().isDebugEnabled()) timer.start();
        const QImage bgra = image.format() == QImage::Format_RGB32 ? image :
            image.convertToFormat(QImage::Format_RGB32);
        if (bgra.isNull()) return {};
        // The capture surface is borrowed only for this synchronous conversion.
        source->format = AV_PIX_FMT_BGRA;
        source->width = bgra.width();
        source->height = bgra.height();
        source->data[0] = const_cast<uint8_t *>(bgra.constBits());
        source->linesize[0] = int(bgra.bytesPerLine());
        source->buf[0] = av_buffer_create(source->data[0], bgra.sizeInBytes(),
            [](void *, uint8_t *) {}, nullptr, AV_BUFFER_FLAG_READONLY);
        const bool ok = source->buf[0] && preparePicture();
        av_frame_unref(source);
        if (!ok) return {};
        if (timer.isValid()) qCDebug(videoLog) << "convert us" << timer.nsecsElapsed() / 1000;
        frame->pts = sequence++;
        refinements = refinementBytes = 0;
        if (mf) return submitNative();
        av_packet_unref(packet);
        // An encoder requiring future input would stall on a static desktop.
        // Reject delayed output, even on platforms reporting low-delay support.
        if (avcodec_send_frame(context, frame) < 0 || avcodec_receive_packet(context, packet) < 0
            || packet->size <= 0 || packet->size > wire::MaxJpeg) return {};
        const QByteArrayView bytes(reinterpret_cast<const char *>(packet->data), packet->size);
        if (!annexB(bytes)) return {};
        if (packet->flags & AV_PKT_FLAG_KEY) qCDebug(videoLog) << "key bytes" << bytes.size();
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

VideoEncoder::VideoEncoder()
    : m_liveRate(qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_RETUNE") != 1),
      m_limitBursts(qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_HRD") != 1) {}
VideoEncoder::~VideoEncoder() = default;
void VideoEncoder::reset() { d.reset(); m_counts = {}; m_refineFailed = false; }
QString VideoEncoder::backend() const { return d ? d->name : QString(); }
bool VideoEncoder::textDesktop() const
{
    return d && d->path == Impl::Path::Hardware && d->content.textDesktop() &&
        (std::max(d->size.width(), d->size.height()) > 1280 ||
         std::min(d->size.width(), d->size.height()) > 720);
}

QByteArray VideoEncoder::refine(const VideoSettings &settings)
{
    // Reuse our own converted NV12 planes. Capture/agent BGRA memory is
    // borrowed and may already contain the next frame. Keep a few slots
    // before the scheduled IDR for the first real changes after a pause.
    if (!d || m_refineFailed || d->path != Impl::Path::Hardware || !d->mf->supportsRefinement() ||
        d->settings != settings || d->sinceIdr + 3 >= d->gop) return {};
    // Limit the displacement of the next periodic IDR across *all* pauses
    // in a GOP. Spend most of that allowance on a compressed initial IDR.
    const int groupLimit = std::clamp(d->gop / 10, 2, 12);
    const bool initial = d->sinceIdr == d->refinements + 1;
    const int maxPictures = initial ? std::max(1, groupLimit * 2 / 3) : 3;
    if (d->groupExtras >= groupLimit || d->refinements >= maxPictures) return {};
    const int kbps = d->settings.bitrateKbps;
    // Bound the episode to roughly half a second of video. This is an
    // admission budget: never discard an already encoded prediction.
    const int budget = std::min(256000, kbps * 60);
    if (d->refinementBytes >= budget) return {};
    if (!d->refinements) {
        // Spend more bits per picture at a much lower submission cadence.
        // Keep the existing burst buffer and restore the motion rate in
        // configure() before the next real frame, even at the same profile.
        const int rate = initial ? std::min(8 * kbps, settings.fps * 530)
                                 : std::min(2 * kbps, settings.fps * 240);
        if (rate > kbps) {
            const auto result = d->mf->setRate(rate, settings.fps, 0);
            d->boosted = result != MfEncoder::RateChange::Rejected;
            if (result != MfEncoder::RateChange::Applied) {
                ++m_counts.rejectedRetunes;
                m_refineFailed = true;
                return {};
            }
            ++m_counts.retunes;
        }
    }
    d->frame->pts = d->sequence++;
    auto bytes = d->submitNative();
    if (bytes.isEmpty()) {
        // An unsuccessful submission might have changed decoder references.
        // Require a fresh independent picture on the next real capture.
        m_refineFailed = true;
        d.reset();
        return {};
    }
    ++d->refinements;
    ++d->groupExtras;
    d->refinementBytes += int(bytes.size());
    qCDebug(videoLog) << "refine picture" << d->refinements << "bytes" << bytes.size()
                      << "total" << d->refinementBytes;
    if (d->sinceIdr == 1 || bytes.size() > 64000) m_refineFailed = true;
    if (bytes.size() > std::min(48000, kbps * 20)) d->refinementBytes = budget;
    return bytes;
}

QByteArray VideoEncoder::encode(const QImage &frame, VideoSettings settings)
{
    if (frame.isNull()) return {};
    settings.height = std::clamp(settings.height, 360, MaxHeight);
    settings.fps = std::clamp(settings.fps, 1, 240);
    settings.bitrateKbps = std::clamp(settings.bitrateKbps, 128, 100000);
    const auto target = frameSize(frame.size(), settings.height, settings.displayLimit);
    const QSize even(target.width() & ~1, target.height() & ~1);
    if (settings.hevc && (!settings.hardware || settings.jpegOnly ||
                          even.width() < 64 || even.height() < 64)) {
        d.reset();
        return {};
    }
    using Path = Impl::Path;
    auto first = Path::Jpeg;
    if (!d || !d->configure(settings, even, *this)) {
        // A failed native activation can cost a full timeout. For this
        // resolution keep the working fallback until a reset or mode change.
        const bool keepPath = d && d->size == even && d->settings.hardware == settings.hardware &&
                              d->settings.jpegOnly == settings.jpegOnly && d->settings.hevc == settings.hevc &&
                              d->path != Path::Jpeg;
        if (!settings.jpegOnly && even.width() >= 64 && even.height() >= 64)
            first = keepPath ? d->path : (settings.hardware ? Path::Hardware : Path::WindowsCpu);
        const auto content = keepPath ? d->content : ScreenContent{};
        d = std::make_unique<Impl>();
        d->content = content;
        d->settings = settings;
        d->size = even;
    } else if (d->path != Path::Jpeg) {
        auto bytes = d->compress(frame);
        if (!bytes.isEmpty()) return bytes;
        if (settings.hevc) {
            d.reset();
            return {};
        }
        // A device can stop producing packets mid-session. Start an
        // independent CPU stream before resorting to per-frame JPEG.
        if (d->path == Path::Hardware || d->path == Path::FfmpegHardware) first = Path::WindowsCpu;
        if (d->path == Path::WindowsCpu) first = Path::Software;
        d->mf.reset();
        d->close();
    }
    for (auto candidate : {Path::Hardware, Path::FfmpegHardware, Path::WindowsCpu, Path::Software}) {
        if (candidate < first) continue;
        if (settings.hevc && candidate != Path::Hardware) break;
        if (candidate == Path::Hardware && !m_liveRate && !settings.hevc) continue;
        if (candidate == Path::WindowsCpu && avcodec_find_encoder_by_name("libx264")) continue;
        if (d->open(candidate, m_limitBursts)) {
            auto bytes = d->compress(frame);
            if (!bytes.isEmpty()) {
                ++m_counts.starts;
                qCDebug(videoLog) << "stream start" << m_counts.starts << d->name << even
                                  << settings.fps << settings.bitrateKbps;
                return bytes;
            }
        }
        qCDebug(videoLog) << "encoder fallback" << int(candidate);
        d->mf.reset();
        d->close();
    }
    // Only the session can switch a negotiated HEVC stream back to H.264.
    if (settings.hevc) {
        d.reset();
        return {};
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
    GpuConverter gpu;
    AVFrame *download = av_frame_alloc();
    QSize surfaceSize;
    AVBufferPool *rgbPool = nullptr;
    QSize rgbSize;
    int pooledImages = 0, gpuFrames = 0;

    ~Impl()
    {
        av_frame_free(&download);
        av_buffer_pool_uninit(&rgbPool);
    }

    AVBufferRef *rgbBuffer(QSize size, size_t bytes)
    {
        if (!rgbPool || rgbSize != size) {
            av_buffer_pool_uninit(&rgbPool);
            rgbSize = size;
            pooledImages = 0;
            // Only this worker requests buffers. The allocator runs on a
            // cache miss, never when a QImage returns to a retired pool.
            rgbPool = av_buffer_pool_init2(bytes, &pooledImages, [](void *opaque, size_t length) -> AVBufferRef * {
                auto &count = *static_cast<int *>(opaque);
                if (count >= 2) return nullptr; // One displayed, one being converted.
                auto *buffer = av_buffer_alloc(length);
                if (buffer) ++count;
                return buffer;
            }, nullptr);
        }
        if (rgbPool) {
            if (auto *buffer = av_buffer_pool_get(rgbPool)) return buffer;
        }
        // A delayed GUI may still hold both slots. Keep the extra frame
        // valid for its entire lifetime without caching the burst peak.
        return av_buffer_alloc(bytes);
    }

    void releaseReadbackCache()
    {
        if (!scale) return;
        av_buffer_pool_uninit(&rgbPool);
        av_frame_unref(download);
        sws_freeContext(scale);
        scale = nullptr;
    }

    bool open(bool hardware, bool hevc = false)
    {
        if (!download || !allocate(avcodec_find_decoder(hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264)))
            return false;
        context->flags |= AV_CODEC_FLAG_LOW_DELAY;
        // Slice workers share one picture. Frame threading would defer the
        // last decoded frame of an idle desktop until more input arrives.
        context->thread_type = FF_THREAD_SLICE;
        context->thread_count = hardware ? 1 : std::clamp(QThread::idealThreadCount() / 2, 1, 4);
        context->max_pixels = MaxWidth * MaxHeight;
        context->err_recognition = AV_EF_EXPLODE;
        context->get_format = chooseFormat;
        if (hardware) {
            // FFmpeg's automatic D3D11 pool already reserves four work
            // surfaces beyond the codec references. Three can be leased by
            // the display while the next picture is decoded or read back.
            static_assert(GpuConverter::Capacity <= 3);
            av_hwdevice_ctx_create(&context->hw_device_ctx, AV_HWDEVICE_TYPE_D3D11VA,
                                   nullptr, nullptr, 0);
        }
        if (hevc && !context->hw_device_ctx) return false;
        return avcodec_open2(context, context->codec, nullptr) >= 0;
    }

    bool decompress(const QByteArray &bytes, bool useGpu, QSize skipSize, DisplayFrame &out,
                    Presentation presentation)
    {
        if (!useGpu) gpu.reset();
        if (av_new_packet(packet, int(bytes.size())) < 0) return false;
        // av_new_packet supplies FFmpeg's required zero padding at the end.
        std::memcpy(packet->data, bytes.constData(), bytes.size());
        const int sent = avcodec_send_packet(context, packet);
        av_packet_unref(packet);
        // The decoder retains its own references. A static desktop may
        // never send another packet to retire our temporary output frame.
        const auto release = qScopeGuard([this] { av_frame_unref(frame); });
        if (sent < 0 || avcodec_receive_frame(context, frame) < 0
            || frame->flags & AV_FRAME_FLAG_CORRUPT || frame->decode_error_flags
            || !validDimensions(frame->width, frame->height)) return false;
        if (context->codec_id == AV_CODEC_ID_HEVC &&
            (context->profile != AV_PROFILE_HEVC_MAIN || frame->format != AV_PIX_FMT_D3D11 ||
             !frame->hw_frames_ctx ||
             reinterpret_cast<const AVHWFramesContext *>(frame->hw_frames_ctx->data)->sw_format != AV_PIX_FMT_NV12))
            return false;
        // Only presentation work is optional. Receive every decoded picture
        // and check it before bypassing the GPU blit or CPU readback/scaling.
        if (!name.isEmpty() && !(frame->flags & AV_FRAME_FLAG_KEY) &&
            skipSize == QSize(frame->width, frame->height) &&
            (frame->format == AV_PIX_FMT_D3D11 || frame->format == AV_PIX_FMT_NV12 ||
             frame->format == AV_PIX_FMT_YUV420P)) return true;
        // A hidden window only needs the last YUV picture. Keep the D3D11
        // path intact: restoring a GPU picture via toImage() forces readback
        // and reallocates the shared textures when normal playback resumes.
        if (presentation == Presentation::DeferSoftware &&
            (frame->format == AV_PIX_FMT_YUV420P || frame->format == AV_PIX_FMT_NV12)) {
            if (auto *ref = av_frame_clone(frame)) {
                releaseReadbackCache();
                out.picture = {ref, [](AVFrame *p) { av_frame_free(&p); }};
                name = QStringLiteral("H.264 · CPU");
                return true;
            }
        }
        if (useGpu && frame->format == AV_PIX_FMT_D3D11) {
            if (auto surface = gpu.convert(frame)) {
                if (auto *ref = av_frame_clone(frame)) {
                    name = context->codec_id == AV_CODEC_ID_HEVC ? QStringLiteral("H.265 · D3D11 GPU")
                                                                : QStringLiteral("H.264 · D3D11 GPU");
                    out = {{}, std::move(surface), {ref, [](AVFrame *p) { av_frame_free(&p); }}};
                    // Avoid thrashing after a transient CPU fallback.
                    if (scale && ++gpuFrames >= 8) releaseReadbackCache();
                    return true;
                }
            }
        }
        out.image = toImage(frame);
        return !out.image.isNull();
    }

    QImage toImage(const AVFrame *decoded)
    {
        gpuFrames = 0;
        const int w = decoded->width, h = decoded->height;
        const AVFrame *pixels = decoded;
        if (decoded->format == AV_PIX_FMT_D3D11) {
            if (!decoded->hw_frames_ctx || !download) return {};
            const auto *hw = reinterpret_cast<const AVHWFramesContext *>(decoded->hw_frames_ctx->data);
            // D3D surfaces may be larger than the visible rectangle. Only
            // reuse the download buffer when both dimensions still match.
            const QSize allocated(hw->width, hw->height);
            if (allocated != surfaceSize || download->width != w || download->height != h
                || download->format != hw->sw_format || !av_frame_is_writable(download)) {
                av_frame_unref(download);
                surfaceSize = allocated;
            }
            if (av_hwframe_transfer_data(download, decoded, 0) < 0) return {};
            pixels = download;
        }
        if (pixels->format != AV_PIX_FMT_NV12 && pixels->format != AV_PIX_FMT_YUV420P) return {};
        const int stride = (w * 4 + 63) & ~63;
        auto *rgb = av_frame_alloc();
        if (!rgb) return {};
        rgb->width = w;
        rgb->height = h;
        rgb->format = AV_PIX_FMT_BGRA;
        rgb->buf[0] = rgbBuffer(QSize(w, h), stride * h + 64);
        rgb->linesize[0] = stride;
        rgb->data[0] = rgb->buf[0] ? rgb->buf[0]->data : nullptr;
        if (!rgb->data[0] || !convert(pixels, rgb)) {
            av_frame_free(&rgb);
            return {};
        }
        name = context && context->codec_id == AV_CODEC_ID_HEVC ? QStringLiteral("H.265 · D3D11") :
               pixels == download ? QStringLiteral("H.264 · D3D11") : QStringLiteral("H.264 · CPU");
        return QImage(rgb->data[0], w, h, rgb->linesize[0], QImage::Format_RGB32,
            [](void *opaque) {
                auto *frame = static_cast<AVFrame *>(opaque);
                av_frame_free(&frame);
            }, rgb);
    }
};

QSize DisplayFrame::size() const
{
    if (surface) return surface->size();
    return picture ? QSize(picture->width, picture->height) : image.size();
}

QImage DisplayFrame::toImage() const
{
    if (!picture) return image;
    VideoDecoder::Impl reader;
    return reader.toImage(picture.get());
}

VideoDecoder::VideoDecoder() = default;
VideoDecoder::~VideoDecoder() = default;
bool VideoDecoder::supportsHevc()
{
    static const bool supported = [] {
        const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_HEVC);
        if (!decoder) return false;
        for (int i = 0; ; ++i) {
            const auto *config = avcodec_get_hw_config(decoder, i);
            if (!config) return false;
            if (config->pix_fmt == AV_PIX_FMT_D3D11 && config->device_type == AV_HWDEVICE_TYPE_D3D11VA &&
                (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) break;
        }
        AVBufferRef *device = nullptr;
        if (av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) < 0)
            return false;
        const auto release = qScopeGuard([&] { av_buffer_unref(&device); });
        const auto *hw = reinterpret_cast<const AVHWDeviceContext *>(device->data);
        auto *video = static_cast<const AVD3D11VADeviceContext *>(hw->hwctx)->video_device;
        BOOL nv12 = FALSE;
        return video && SUCCEEDED(video->CheckVideoDecoderFormat(&D3D11_DECODER_PROFILE_HEVC_VLD_MAIN,
                                                                 DXGI_FORMAT_NV12, &nv12)) && nv12;
    }();
    return supported;
}
void VideoDecoder::reset() { d.reset(); }
QString VideoDecoder::backend() const { return d ? d->name : QString(); }

QImage VideoDecoder::decode(const QByteArray &packet, bool hardware)
{
    return decodeForDisplay(packet, false, hardware).image;
}

DisplayFrame VideoDecoder::decodeForDisplay(const QByteArray &packet, bool gpu, bool hardware)
{
    DisplayFrame result;
    decodeQueued(packet, gpu, hardware, {}, result);
    return result;
}

bool VideoDecoder::decodeQueued(const QByteArray &packet, bool gpu, bool hardware, QSize skipSize,
                                DisplayFrame &out, bool hevc, Presentation presentation)
{
    out = {};
    if (packet.isEmpty() || packet.size() > wire::MaxJpeg) {
        if (hevc) reset();
        return false;
    }
    if (d && d->context && (d->context->codec_id == AV_CODEC_ID_HEVC) != hevc) reset();
    if (!d) d = std::make_unique<Impl>();
    if (hevc) {
        HevcPicture picture;
        if (hardware && hevcPicture(packet, picture) &&
            (d->context || (!picture.parameterSets.isEmpty() && d->open(true, true))) &&
            d->decompress(packet, gpu, skipSize, out, presentation)) return true;
        reset();
        return false;
    }
    if (packet.startsWith("\xff\xd8")) {
        if (d->context) d = std::make_unique<Impl>();
        d->name = QStringLiteral("JPEG · CPU");
        out.image = codec::decode(packet);
        return !out.image.isNull();
    }
    if (!annexB(packet) || (!d->context && !hasParameterSets(packet))) return false;
    if ((d->context || d->open(hardware)) && d->decompress(packet, gpu && hardware, skipSize, out, presentation))
        return true;
    // D3D may fail even after opening the device. Restart in software only
    // from an independently decodable packet, never from a predicted frame.
    const bool retry = hardware && hasParameterSets(packet);
    d = std::make_unique<Impl>();
    if (retry && d->open(false) && d->decompress(packet, false, {}, out, presentation)) return true;
    reset();
    return false;
}
}
