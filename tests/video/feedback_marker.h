#pragma once

#include "document.h"
#include "video.h"
#include <QThread>
#include <functional>

// Send a cumulative input count as seven black/white pairs. Every measurement
// ends with a real decoded pixel transition, including after a retransmission.
// Several inputs can legitimately become visible in the same picture.
class FeedbackMarker {
public:
    explicit FeedbackMarker(QObject *context) : reply(context) {}
    bool valid() const { return !document.isNull(); }

    void encode(int index, int count, std::function<void(QByteArray)> done)
    {
        QMetaObject::invokeMethod(sender.object, [this, index, count, done] {
            auto frame = document.copy(0, index * 9, 1920, 1080);
            QPainter p(&frame);
            for (int bit = 0; bit < 7; ++bit) {
                const bool one = count & (1 << bit);
                p.fillRect(bit * 32, 0, 32, 32, one ? Qt::white : Qt::black);
                p.fillRect(bit * 32, 32, 32, 32, one ? Qt::black : Qt::white);
            }
            p.end();
            auto data = sender.object->encoder.encode(frame, {1080, 30, 4000});
            if (!sender.object->encoder.backend().contains("MF")) data.clear();
            QMetaObject::invokeMethod(reply, [done, data] { done(data); });
        });
    }

    void decode(QByteArray bytes, std::function<void(int)> done)
    {
        QMetaObject::invokeMethod(receiver.object, [this, bytes, done] {
            const auto frame = receiver.object->decoder.decode(bytes, true);
            int value = -1;
            if (frame.size() == QSize(1920, 1080) && receiver.object->decoder.backend().contains("D3D11")) {
                value = 0;
                for (int bit = 0; bit < 7; ++bit) {
                    const int x = bit * 32 + 16;
                    const int a = qGray(frame.pixel(x, 16)), b = qGray(frame.pixel(x, 48));
                    if (a > 192 && b < 64) value |= 1 << bit;
                    else if (b <= 192 || a >= 64) { value = -1; break; }
                }
            }
            QMetaObject::invokeMethod(reply, [done, value] { done(value); });
        });
    }

private:
    struct Encode : QObject { codec::VideoEncoder encoder; };
    struct Decode : QObject { codec::VideoDecoder decoder; };
    template<class T> struct Worker {
        QThread thread;
        T *object = new T;
        Worker()
        {
            object->moveToThread(&thread);
            QObject::connect(&thread, &QThread::finished, object, &QObject::deleteLater);
            thread.start();
        }
        ~Worker() { thread.quit(); thread.wait(); }
    };
    QObject *reply;
    QImage document = scrollingDocument();
    Worker<Encode> sender;
    Worker<Decode> receiver;
};
