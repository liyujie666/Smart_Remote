#include "audio.h"
#include "protocol.h"
#include <QScopeGuard>
#include <QThread>
#include <QtEndian>
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

extern "C" {
#include <libswresample/swresample.h>
}

using Microsoft::WRL::ComPtr;

namespace {
qint64 monotonicMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// IMA ADPCM. Every packet contains two independent predictor/index pairs, so
// dropping a packet during congestion does not corrupt the following one.
constexpr int Step[] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
    598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
    2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767
};
constexpr int Adjust[] = {-1, -1, -1, -1, 2, 4, 6, 8};
constexpr int MaxIndex = sr::wire::MaxAudioIndex;
static_assert(std::size(Step) == MaxIndex + 1);

struct Predictor {
    int value = 0, index = 0;

    qint16 apply(int code)
    {
        const int step = Step[index];
        int change = step >> 3;
        if (code & 4) change += step;
        if (code & 2) change += step >> 1;
        if (code & 1) change += step >> 2;
        value = std::clamp(value + ((code & 8) ? -change : change), -32768, 32767);
        index = std::clamp(index + Adjust[code & 7], 0, MaxIndex);
        return qint16(value);
    }

    int encode(qint16 sample)
    {
        int code = sample < value ? 8 : 0;
        int diff = std::abs(sample - value);
        const int step = Step[index];
        if (diff >= step) { code |= 4; diff -= step; }
        if (diff >= step >> 1) { code |= 2; diff -= step >> 1; }
        if (diff >= step >> 2) code |= 1;
        apply(code);
        return code;
    }
};
}

QByteArray audio::encode(const PcmBlock &pcm)
{
    QByteArray packet(PacketBytes, Qt::Uninitialized);
    Predictor state[2];
    for (int ch = 0; ch < 2; ++ch) {
        auto &p = state[ch];
        p.value = pcm[ch];
        const int delta = std::abs(pcm[ch + 2] - p.value);
        while (p.index < MaxIndex && Step[p.index] < delta) ++p.index;
        qToLittleEndian(pcm[ch], packet.data() + 3 * ch);
        packet[3 * ch + 2] = char(p.index);
    }
    for (int i = 1; i < Frames; ++i)
        packet[5 + i] = char(state[0].encode(pcm[2 * i]) | (state[1].encode(pcm[2 * i + 1]) << 4));
    return packet;
}

bool audio::validPacket(QByteArrayView packet)
{
    return sr::wire::validAudio(wire::bytes(packet));
}

bool audio::decode(QByteArrayView packet, PcmBlock &pcm)
{
    if (!validPacket(packet)) return false;
    Predictor state[2];
    for (int ch = 0; ch < 2; ++ch) {
        pcm[ch] = qFromLittleEndian<qint16>(packet.data() + 3 * ch);
        state[ch] = {pcm[ch], quint8(packet[3 * ch + 2])};
    }
    for (int i = 1; i < Frames; ++i) {
        const auto pair = quint8(packet[5 + i]);
        pcm[2 * i] = state[0].apply(pair & 15);
        pcm[2 * i + 1] = state[1].apply(pair >> 4);
    }
    return true;
}

audio::MixConverter::~MixConverter() { swr_free(&m_swr); }

bool audio::MixConverter::configure(const WAVEFORMATEX &f)
{
    swr_free(&m_swr);
    if (!f.nChannels || f.nChannels > 32 || f.nSamplesPerSec < 8000 || f.nSamplesPerSec > 384000
        || f.nBlockAlign * 8 != f.nChannels * f.wBitsPerSample) return false;
    DWORD mask = 0;
    WORD tag = f.wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE) {
        if (f.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) return false;
        const auto &ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE &>(f);
        static constexpr GUID pcm{STATIC_KSDATAFORMAT_SUBTYPE_PCM};
        static constexpr GUID floating{STATIC_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT};
        if (ext.SubFormat == pcm) tag = WAVE_FORMAT_PCM;
        else if (ext.SubFormat == floating) tag = WAVE_FORMAT_IEEE_FLOAT;
        else return false;
        mask = ext.dwChannelMask;
    }
    AVSampleFormat samples = AV_SAMPLE_FMT_NONE;
    if (tag == WAVE_FORMAT_IEEE_FLOAT && f.wBitsPerSample == 32) samples = AV_SAMPLE_FMT_FLT;
    if (tag == WAVE_FORMAT_PCM && f.wBitsPerSample == 16) samples = AV_SAMPLE_FMT_S16;
    if (tag == WAVE_FORMAT_PCM && (f.wBitsPerSample == 24 || f.wBitsPerSample == 32))
        samples = AV_SAMPLE_FMT_S32;
    if (samples == AV_SAMPLE_FMT_NONE) return false;

    const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    AVChannelLayout layout{};
    const auto cleanup = qScopeGuard([&] { av_channel_layout_uninit(&layout); });
    if (mask) {
        if (av_channel_layout_from_mask(&layout, mask) < 0 || layout.nb_channels != f.nChannels)
            return false;
    } else av_channel_layout_default(&layout, f.nChannels);
    if (swr_alloc_set_opts2(&m_swr, &stereo, AV_SAMPLE_FMT_S16, Rate, &layout, samples,
                            int(f.nSamplesPerSec), 0, nullptr) < 0 || swr_init(m_swr) < 0) {
        swr_free(&m_swr);
        return false;
    }
    m_stride = f.nBlockAlign;
    m_channels = f.nChannels;
    return true;
}

bool audio::MixConverter::convert(const unsigned char *source, int frames, QByteArray &pcm,
                                  bool discontinuity)
{
    pcm.clear();
    if (!m_swr || frames < 1 || frames > 384000) return false;
    if (discontinuity) {
        swr_close(m_swr);
        if (swr_init(m_swr) < 0) return false;
    }
    const bool packed24 = m_stride == 3 * m_channels;
    if (!source || packed24) {
        // FFmpeg stores 24-bit PCM in the most significant bits of S32.
        m_scratch.fill(0, frames * (packed24 ? 4 * m_channels : m_stride));
        if (source)
            for (int i = 0; i < frames * m_channels; ++i)
                std::memcpy(m_scratch.data() + 4 * i + 1, source + 3 * i, 3);
        source = reinterpret_cast<const unsigned char *>(m_scratch.constData());
    }
    const int capacity = swr_get_out_samples(m_swr, frames);
    if (capacity <= 0) return false;
    pcm.resize(4 * capacity);
    auto *dest = reinterpret_cast<unsigned char *>(pcm.data());
    const int count = swr_convert(m_swr, &dest, capacity, &source, frames);
    if (count < 0) return false;
    pcm.resize(4 * count);
    return true;
}

bool audio::PacketQueue::push(const QByteArray &packet, qint64 now)
{
    if (!validPacket(packet)) return false;
    QMutexLocker guard(&m_lock);
    if (m_packets.size() == Capacity) m_packets.removeFirst();
    m_packets.append({packet, now});
    return m_packets.size() == 1;
}

void audio::PacketQueue::discardExpired(qint64 now)
{
    while (!m_packets.isEmpty() && now - m_packets.first().arrived >= Capacity * PeriodMs)
        m_packets.removeFirst();
}

QByteArray audio::PacketQueue::takeForPlayback(qint64 now, bool deviceEmpty)
{
    QMutexLocker guard(&m_lock);
    discardExpired(now);
    if (m_packets.isEmpty()) {
        if (deviceEmpty && m_playing) {
            m_emptySince = now;
            m_playing = false;
        }
        return {};
    }
    // Refill after an underrun. Bound the wait even for the last short
    // sound before silence (the sender suppresses entirely silent blocks).
    if (!m_playing) {
        if (m_emptySince >= 0) {
            m_prefill = now - m_emptySince < 100 ? std::min(4, m_prefill + 1) : 2;
            m_emptySince = -1;
            m_played = 0;
        }
        if (m_packets.size() < m_prefill &&
            now - m_packets.first().arrived < (m_prefill - 1) * PeriodMs) return {};
        m_playing = true;
    }
    if (++m_played >= 200) {
        m_prefill = std::max(2, m_prefill - 1);
        m_played = 0;
    }
    return m_packets.takeFirst().bytes;
}

QList<QByteArray> audio::PacketQueue::drain(qint64 now)
{
    QMutexLocker guard(&m_lock);
    discardExpired(now);
    QList<QByteArray> result;
    result.reserve(m_packets.size());
    for (auto &packet : m_packets) result.append(std::move(packet.bytes));
    m_packets.clear();
    return result;
}

class AudioEngine::Stream final : public QThread {
public:
    Stream(AudioEngine *owner, Mode mode, quint64 generation)
        : m_owner(owner), m_mode(mode), m_generation(generation) {}

    audio::PacketQueue packets;

private:
    AudioEngine *const m_owner;
    const Mode m_mode;
    const quint64 m_generation;
    audio::MixConverter m_converter;
    QByteArray m_converted;
    audio::PcmBlock m_pcm{};
    UINT32 m_used = 0;

    void run() override
    {
        if (stream() || isInterruptionRequested()) return;
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, id = m_generation, mode = m_mode] {
            if (owner->m_generation != id) return;
            owner->setMode(Off);
            emit owner->failed(mode == Capture
                ? tr("无法采集系统声音，请检查默认播放设备。画面共享仍可继续。")
                : tr("无法播放远程声音，请检查默认播放设备。画面接收仍可继续。"));
        }, Qt::QueuedConnection);
    }

    bool stream()
    {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return false;
        const auto uninit = qScopeGuard([] { CoUninitialize(); });
        const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) return false;
        const auto close = qScopeGuard([event] { CloseHandle(event); });
        ComPtr<IMMDeviceEnumerator> devices;
        ComPtr<IMMDevice> output;
        ComPtr<IAudioClient> client;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(devices.GetAddressOf()))) ||
            FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, output.GetAddressOf()))) return false;

        UINT32 capacity = 0;
        const auto open = [&](bool events) {
            client.Reset(); // WASAPI requires a fresh client for each initialization.
            if (FAILED(output->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void **>(client.GetAddressOf())))) return false;
            const WAVEFORMATEX stereo{WAVE_FORMAT_PCM, 2, audio::Rate, audio::Rate * 4, 4, 16, 0};
            WAVEFORMATEX *mix = nullptr;
            const auto release = qScopeGuard([&] { CoTaskMemFree(mix); });
            DWORD flags = events ? AUDCLNT_STREAMFLAGS_EVENTCALLBACK : 0;
            if (m_mode == Capture) {
                flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
                if (FAILED(client->GetMixFormat(&mix)) || !m_converter.configure(*mix)) return false;
            } else flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            // Shared event-driven mode requires zero duration and periodicity.
            // Retry with a 30 ms polling buffer if the event period is too small.
            if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, events ? 0 : 300000,
                                          0, mix ? mix : &stereo, nullptr)) ||
                (events && FAILED(client->SetEventHandle(event))) ||
                FAILED(client->GetBufferSize(&capacity))) return false;
            return capacity >= (mix ? mix->nSamplesPerSec / 100 : 2 * audio::Frames);
        };
        const bool events = open(true);
        if (!events && !open(false)) return false;

        ComPtr<IAudioCaptureClient> input;
        ComPtr<IAudioRenderClient> render;
        if (m_mode == Capture) {
            if (FAILED(client->GetService(IID_PPV_ARGS(input.GetAddressOf())))) return false;
        } else if (FAILED(client->GetService(IID_PPV_ARGS(render.GetAddressOf())))) return false;

        if (isInterruptionRequested() || FAILED(client->Start())) return false;
        const auto stop = qScopeGuard([&] { client->Stop(); });
        while (!isInterruptionRequested()) {
            // The timeout also supports older Windows builds without loopback events.
            if (WaitForSingleObject(event, events ? 15 : 5) == WAIT_FAILED) return false;
            if (isInterruptionRequested()) break;
            if (input) {
                if (!capture(input.Get())) return false;
            } else if (!playback(client.Get(), render.Get(), capacity)) return false;
        }
        return true;
    }

    bool capture(IAudioCaptureClient *input)
    {
        while (!isInterruptionRequested()) {
            BYTE *samples = nullptr;
            UINT32 count = 0;
            DWORD flags = 0;
            const auto hr = input->GetBuffer(&samples, &count, &flags, nullptr, nullptr);
            if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
            if (FAILED(hr)) return false;
            const bool gap = flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY;
            if (gap) m_used = 0;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) samples = nullptr;
            const bool ok = m_converter.convert(samples, int(count), m_converted, gap);
            if (FAILED(input->ReleaseBuffer(count)) || !ok) return false;
            const auto available = UINT32(m_converted.size() / 4);
            for (UINT32 offset = 0; offset < available;) {
                const auto frames = std::min(available - offset, audio::Frames - m_used);
                std::memcpy(m_pcm.data() + 2 * m_used, m_converted.constData() + 4 * offset, 4 * frames);
                offset += frames;
                m_used += frames;
                if (m_used != audio::Frames) continue;
                m_used = 0;
                if (std::all_of(m_pcm.begin(), m_pcm.end(), [](qint16 v) { return v == 0; })) continue;
                if (packets.push(audio::encode(m_pcm), monotonicMs())) {
                    QMetaObject::invokeMethod(m_owner, [owner = m_owner, id = m_generation] {
                        if (owner->m_generation != id) return;
                        const auto batch = owner->m_stream->packets.drain(monotonicMs());
                        for (const auto &packet : batch) {
                            if (owner->m_generation != id) break;
                            emit owner->packetReady(packet);
                        }
                    }, Qt::QueuedConnection);
                }
            }
        }
        return true;
    }

    bool playback(IAudioClient *client, IAudioRenderClient *render, UINT32 capacity)
    {
        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) return false;
        // Keep at most two periods in WASAPI. Additional jitter headroom
        // stays in the bounded software queue, where stale audio can expire.
        const auto now = monotonicMs();
        while (padding + audio::Frames <= std::min<UINT32>(capacity, 2 * audio::Frames)) {
            const auto packet = packets.takeForPlayback(now, !padding);
            if (packet.isEmpty()) break;
            if (!audio::decode(packet, m_pcm)) return false;
            BYTE *dst = nullptr;
            if (FAILED(render->GetBuffer(audio::Frames, &dst))) return false;
            std::memcpy(dst, m_pcm.data(), audio::Frames * 4);
            if (FAILED(render->ReleaseBuffer(audio::Frames, 0))) return false;
            padding += audio::Frames;
        }
        return true;
    }
};

AudioEngine::AudioEngine(QObject *parent) : QObject(parent) {}
AudioEngine::~AudioEngine() { setMode(Off); }

void AudioEngine::setMode(Mode mode)
{
    if (m_mode == mode) return;
    m_mode = mode;
    restart();
}

void AudioEngine::setMuted(bool muted)
{
    if (m_muted == muted) return;
    m_muted = muted;
    if (m_mode == Playback) restart();
}

void AudioEngine::restart()
{
    ++m_generation;
    if (m_stream) {
        m_stream->requestInterruption();
        m_stream->wait();
        m_stream.reset();
    }
    if (m_mode == Off || (m_mode == Playback && m_muted)) return;
    m_stream = std::make_unique<Stream>(this, m_mode, m_generation);
    m_stream->start();
}

void AudioEngine::play(const QByteArray &packet)
{
    if (m_mode == Playback && m_stream) m_stream->packets.push(packet, monotonicMs());
}
