#pragma once

#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>

inline QByteArray releaseFile(const QString &name)
{
    if (qEnvironmentVariableIsEmpty("SR_TEST_RELEASE_DIR")) return {};
    QFile file(qEnvironmentVariable("SR_TEST_RELEASE_DIR") + "/" + name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

// Exercises the production reply handlers without network traffic or a test key in the client.
class TestUpdateReply : public QNetworkReply {
public:
    TestUpdateReply(const QNetworkRequest &request, QByteArray body, int status, NetworkError error,
                    const QUrl &redirect, QObject *parent, int delay = 0)
        : QNetworkReply(parent), data(std::move(body))
    {
        setRequest(request);
        setUrl(request.url());
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
        open(ReadOnly | Unbuffered);
        QTimer::singleShot(delay, this, [this, redirect, error] {
            if (isFinished()) return;
            if (!redirect.isEmpty()) {
                connect(this, &QNetworkReply::redirectAllowed, this, [this, redirect] { setUrl(redirect); });
                emit redirected(redirect);
            }
            if (isFinished()) return;
            emit readyRead();
            if (isFinished()) return;
            if (error != NoError) setError(error, "simulated transfer error");
            setFinished(true);
            emit finished();
        });
    }
    void abort() override
    {
        setFinished(true);
        emit finished();
    }
    qint64 bytesAvailable() const override { return data.size() - offset; }
protected:
    qint64 readData(char *out, qint64 length) override
    {
        const auto count = qMin(length, bytesAvailable());
        if (count <= 0) return -1;
        memcpy(out, data.constData() + offset, count);
        offset += count;
        return count;
    }
private:
    QByteArray data;
    qint64 offset = 0;
};

class TestUpdateNetwork : public QNetworkAccessManager {
public:
    QByteArray body;
    QUrl redirect;
    int status = 200;
    int delay = 0;
    QList<QByteArray> replies;
    QList<QNetworkReply::NetworkError> errors;
    QList<QUrl> requests;
protected:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override
    {
        requests.append(request.url());
        const auto error = errors.isEmpty() ? QNetworkReply::NoError : errors.takeFirst();
        return new TestUpdateReply(request, replies.isEmpty() ? body : replies.takeFirst(), status, error, redirect, this, delay);
    }
};
