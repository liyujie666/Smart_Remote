#pragma once

#include <QByteArray>
#include <QList>
#include <QMutex>
#include <QObject>
#include <array>
#include <sr/wire.h>
#include <memory>

struct SwrContext;
struct tWAVEFORMATEX;

namespace audio {
constexpr int Rate = 48000;
constexpr int Frames = sr::wire::AudioFrames;
constexpr int PacketBytes = sr::wire::AudioBytes;
static_assert(Frames == Rate / 100); // 10 ms, interleaved stereo
using PcmBlock = std::array<qint16, Frames * 2>;

QByteArray encode(const PcmBlock &pcm);
bool validPacket(QByteArrayView packet);
bool decode(QByteArrayView packet, PcmBlock &pcm);

// Convert WASAPI's negotiated mix to interleaved stereo PCM16 at Rate Hz.
class MixConverter final {
public:
    MixConverter() = default;
    ~MixConverter();
    Q_DISABLE_COPY(MixConverter)
    bool configure(const tWAVEFORMATEX &format);
    // A null source represents a WASAPI silent buffer of the given length.
    bool convert(const unsigned char *source, int frames, QByteArray &pcm, bool discontinuity = false);
private:
    SwrContext *m_swr = nullptr;
    int m_stride = 0, m_channels = 0;
    QByteArray m_scratch;
};

// Both directions evict old packets. Capture schedules only one GUI notification
// per non-empty batch, so a busy GUI cannot accumulate unbounded queued signals.
class PacketQueue final {
public:
    static constexpr int Capacity = 6;
    static constexpr int PeriodMs = Frames * 1000 / Rate;
    // Times are on the same monotonic clock in the producer and consumer.
    bool push(const QByteArray &packet, qint64 now); // true on empty -> non-empty
    QByteArray takeForPlayback(qint64 now, bool deviceEmpty);
    QList<QByteArray> drain(qint64 now);
private:
    struct Packet { QByteArray bytes; qint64 arrived; };
    void discardExpired(qint64 now);
    QMutex m_lock;
    QList<Packet> m_packets;
    bool m_playing = false;
    int m_prefill = 2, m_played = 0;
    qint64 m_emptySince = -1;
};
}

// All public methods run on the session thread. COM belongs to the audio thread.
class AudioEngine final : public QObject {
    Q_OBJECT
public:
    enum Mode { Off, Capture, Playback };
    explicit AudioEngine(QObject *parent = nullptr);
    ~AudioEngine() override;
    void setMode(Mode mode);
    void setMuted(bool muted);
    void play(const QByteArray &packet);

signals:
    void packetReady(const QByteArray &packet);
    void failed(const QString &message);

private:
    class Stream;
    void restart();
    Mode m_mode = Off;
    bool m_muted = false;
    quint64 m_generation = 0;
    std::unique_ptr<Stream> m_stream;
};
