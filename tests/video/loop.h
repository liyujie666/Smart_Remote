#pragma once
#include <QElapsedTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

// Only forward ciphertext between the two loopback peers. Limit the video
// direction including TLS overhead. Cap unused credit to 10 ms so a pause
// cannot buy an instantaneous IDR. Zero selects the 16 -> 4 Mbps step.
class VideoLink : public QTcpServer {
public:
    void forward(quint16 port, const QElapsedTimer &timeline, int fixedKbps = 0,
                 int (*schedule)(int) = nullptr)
    {
        auto *downstream = nextPendingConnection();
        downstream->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        connect(&upstream, &QTcpSocket::connected, this, [this] {
            upstream.setSocketOption(QAbstractSocket::LowDelayOption, 1);
        });
        upstream.connectToHost(QHostAddress::LocalHost, port);
        tick.start();
        pump.setTimerType(Qt::PreciseTimer);
        connect(&pump, &QTimer::timeout, this, [this, downstream, &timeline, fixedKbps, schedule] {
            if (upstream.state() != QAbstractSocket::ConnectedState) return;
            const int ms = timeline.isValid() ? int(timeline.elapsed()) : 0;
            const int bytesPerMs = schedule ? schedule(ms) / 8 :
                (fixedKbps ? fixedKbps / 8 : (ms >= 3000 ? 500 : 2000));
            const auto now = tick.elapsed();
            // Cap *unused* time, not service owed to a busy link. A delayed
            // Windows timer tick can itself be longer than 10 ms.
            if (schedule) {
                const auto elapsed = now - previous;
                credit = qMin<qint64>(10 * bytesPerMs, credit)
                       + qMin<qint64>(elapsed, 50) * bytesPerMs;
                if (elapsed > 50 && upstream.bytesAvailable()) lostMs += elapsed - 50;
            } else {
                credit = qMin<qint64>(10 * bytesPerMs, credit + (now - previous) * bytesPerMs);
            }
            previous = now;
            if (downstream->bytesAvailable()) upstream.write(downstream->readAll());
            if (credit && upstream.bytesAvailable()) {
                const auto part = upstream.read(credit);
                credit -= part.size();
                downstream->write(part);
                if (schedule) {
                    if (forwarded.size() <= ms / 1000) forwarded.resize(ms / 1000 + 1);
                    forwarded[ms / 1000] += part.size();
                }
            }
        });
        pump.start(schedule ? 1 : 2);
    }
    void stop() { pump.stop(); }
    QList<qint64> forwarded;
    qint64 lostMs = 0;
private:
    QTcpSocket upstream;
    QTimer pump;
    QElapsedTimer tick;
    qint64 credit = 0, previous = 0;
};
