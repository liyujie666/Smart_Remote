// Opt-in, synthetic Windows memory measurements. No real desktop, input,
// account, update requests or system tray icon. Run each case in a fresh process.
#include "bridge.h"
#include "codec.h"
#include "desktopview.h"
#include "devicecover.h"
#include "session.h"
#include "updater.h"
#include <QCryptographicHash>
#include <QLoggingCategory>
#include <QPainter>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>
#include <windows.h>
#include <psapi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <iostream>

namespace {
// The opt-in foreground run times actual new textures, not UI animations
// or packet arrivals. Use the existing trace, without writing per-frame logs.
bool foreground = false;
QList<qint64> textureGaps, textureTimes;
void trace(QtMsgType type, const QMessageLogContext &ctx, const QString &message)
{
    if (type != QtDebugMsg || qstrcmp(ctx.category, "smartremote.video")) {
        std::fprintf(stderr, "%s\n", qPrintable(message));
        return;
    }
    if (!message.startsWith("texture seq=")) return;
    // Called on the render thread during scene graph sync, with the GUI
    // thread blocked. The GUI thread snapshots the lists between frames.
    const auto field = [&](QLatin1StringView key) {
        const auto pos = message.indexOf(key);
        if (pos < 0) qFatal("Incomplete video trace");
        return QStringView(message).mid(pos + key.size()).split(' ').first().toLongLong();
    };
    textureTimes.append(field(QLatin1StringView("rx_to_texture_us=")));
    textureGaps.append(field(QLatin1StringView("gap_us=")));
}

double gpuMemory(DXGI_MEMORY_SEGMENT_GROUP segment)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIAdapter3> info;
    DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapters1(0, &adapter)) || FAILED(adapter.As(&info)) ||
        FAILED(info->QueryVideoMemoryInfo(0, segment, &memory))) return -1;
    return memory.CurrentUsage / 1048576.;
}

void sample(const char *role, int round, const char *stage)
{
    PROCESS_MEMORY_COUNTERS_EX info{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&info),
                              sizeof(info))) qFatal("Cannot read process counters");
    std::printf("%s,%d,%s,%.2f,%.2f,%.2f", role, round, stage, info.PrivateUsage / 1048576.,
                info.WorkingSetSize / 1048576., info.PeakWorkingSetSize / 1048576.);
    if (foreground) {
        std::printf(",%.2f,%.2f", gpuMemory(DXGI_MEMORY_SEGMENT_GROUP_LOCAL),
                    gpuMemory(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL));
        if (qstrcmp(role, "viewer") == 0 && qstrcmp(stage, "active") == 0) {
            constexpr int warm = 20;
            if (textureGaps.size() <= warm) qFatal("Insufficient rendered frames");
            auto gaps = textureGaps.sliced(warm);
            auto times = textureTimes.sliced(warm);
            const auto first = textureTimes.first();
            std::sort(gaps.begin(), gaps.end());
            std::sort(times.begin(), times.end());
            if (gaps.first() <= 0) qFatal("Interrupted texture sequence");
            const auto count = gaps.size(), p95 = (95 * count - 1) / 100;
            qint64 elapsed = 0;
            for (auto gap : gaps) elapsed += gap;
            std::printf(",%d,%.2f,%.3f,%.3f,%.3f,%.3f", int(count), count * 1e6 / elapsed,
                        gaps[p95] / 1000., gaps.back() / 1000., times[p95] / 1000., first / 1000.);
        } else std::printf(",,,,,,");
    }
    std::puts("");
    std::fflush(stdout);
}

void covers()
{
    Wallpapers cache;
    cache.start(QString(64, 'f'), true);
    QVariantList rows;
    QMap<QString, QByteArray> files;
    QImage image(640, 360, QImage::Format_RGB32);
    for (int i = 0; i < 63; ++i) {
        const auto id = QString::number(i, 16).rightJustified(64, '0');
        image.fill(qRgb(25, i * 4, 137));
        const auto data = codec::encode(image);
        files.insert(id, data);
        const auto hash = QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
        rows.append(QVariantMap{{"id", id}, {"cover", QString::fromLatin1(hash)}});
    }
    QObject::connect(&cache, &Wallpapers::send, &cache, [&](const QJsonObject &msg) {
        const auto id = msg["id"].toString();
        cache.receive(id, files.take(id));
    });
    sample("cache", 0, "empty");
    cache.observe(rows);
    if (!QTest::qWaitFor([&] { return cache.images().size() == rows.size(); }, 30000))
        qFatal("Incomplete cover set");
    sample("cache", 0, "63_covers");
    cache.stop();
    sample("cache", 0, "cleared");
}

void backlog()
{
    QByteArray idr;
    {
        QImage image(1920, 1080, QImage::Format_RGB32);
        image.fill(Qt::red);
        codec::VideoEncoder encoder;
        idr = encoder.encode(image, {1080, 30, 12000, false});
        if (idr.isEmpty() || idr.startsWith("\xff\xd8")) qFatal("Requires software H.264");
    }
    codec::VideoDecoder decoder;
    QList<QImage> queue;
    for (int i = 0; i < 6; ++i) {
        queue.append(decoder.decode(idr, false));
        if (queue.last().size() != QSize(1920, 1080)) qFatal("Decode failed");
    }
    sample("decoder", 0, "six_held");
    queue.clear();
    if (decoder.decode(idr, false).isNull()) qFatal("Reuse failed");
    sample("decoder", 0, "drained");
    decoder.reset();
    sample("decoder", 0, "reset");
}

void sessions(bool viewer, quint16 port, int mode)
{
    QTemporaryDir dir;
    if (!dir.isValid()) qFatal("No temporary directory");
    const char *role = viewer ? "viewer" : "host";
    Session session({{QHostAddress::LocalHost, 8}}, port, dir.filePath("profile.dat"));
    session.configureVideo(1080, 60, 12, mode, false);
    Updater updater(session);
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{"updater", QVariant::fromValue(&updater)}});
    engine.rootContext()->setContextProperty("session", &session);
    engine.load(QUrl("qrc:/qml/Main.qml"));
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
    auto *view = window ? window->findChild<DesktopView *>("desktopView") : nullptr;
    if (!view) qFatal("No desktop view");
    window->setProperty("trayAvailable", true);
    Bridge bridge(session, *view, *window, [n = 0](QString &, bool, bool) mutable {
        QImage image(1920, 1080, QImage::Format_RGB32);
        image.fill(qRgb(17, 38, 92));
        QPainter(&image).fillRect((n++ * 23) % 1460, 280, 460, 360, Qt::cyan);
        return image;
    }, [](const wire::Input &) { return false; });
    int frames = 0;
    QEventLoop playback;
    const auto received = [&] {
        if (++frames == 200 && foreground) playback.quit();
    };
    QObject::connect(&session, &Session::frameAcknowledged, &playback, received);
    QObject::connect(&session, &Session::frameReceived, &playback, received);
    const auto tray = [&](bool hide) {
        if (!QMetaObject::invokeMethod(window, hide ? "hideToTray" : "showFromTray") ||
            !QTest::qWaitFor([&] { return window->isExposed() != hide; }, 3000)) qFatal("Tray failed");
        QTest::qWait(hide && session.state() == Session::Idle ? 2500 : 350);
    };
    QTest::qWait(500);
    sample(role, 0, "idle");
    if (!foreground) {
        tray(true);
        sample(role, 0, "tray");
        tray(false);
    }
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    for (int round = 1; round <= 3; ++round) {
        frames = 0;
        textureTimes.clear();
        textureGaps.clear();
        if (viewer) {
            std::string invitation;
            if (!(std::cin >> invitation)) qFatal("Missing invitation");
            session.join("127.0.0.1", QString::fromStdString(invitation));
        } else {
            session.host("127.0.0.1");
            if (session.state() != Session::Listening) qFatal("Listen failed");
            if (round == 1) {
                child.start(QCoreApplication::applicationFilePath(),
                            {foreground ? "foreground-viewer" : "viewer",
                             QString::number(port), QString::number(mode)});
                if (!child.waitForStarted()) qFatal("Cannot launch loopback viewer");
            }
            child.write(session.code().toLatin1() + '\n');
        }
        if (!QTest::qWaitFor([&] { return session.state() ==
                (viewer ? Session::Waiting : Session::Authorizing); }, 10000)) qFatal("Handshake failed");
        sample(role, round, "consent");
        if (!viewer) {
            QTest::qWait(200);
            session.approve(false, false);
        }
        if (foreground) {
            // Use the regular Qt event loop: polling with qWaitFor adds
            // scheduler sleeps to every network and render callback.
            QTimer watchdog;
            watchdog.setSingleShot(true);
            QObject::connect(&watchdog, &QTimer::timeout, &playback, &QEventLoop::quit);
            watchdog.start(12000);
            if (frames < 200) playback.exec();
            if (frames < 200) qFatal("Media stalled");
        } else if (!QTest::qWaitFor([&] { return frames >= 40; }, 12000)) qFatal("Media stalled");
        if (viewer && view->frameSize() != QSize(1920, 1080)) qFatal("Incorrect video size");
        qInfo() << role << session.backend();
        sample(role, round, "active");
        if (!foreground) {
            const int beforeHide = frames;
            tray(true);
            sample(role, round, "active_tray");
            if (frames <= beforeHide) qFatal("No background frames");
            tray(false);
        }
        if (!viewer) {
            QTest::qWait(300);
            session.stop();
        }
        if (!QTest::qWaitFor([&] { return session.state() == Session::Idle; }, 5000))
            qFatal("Disconnect failed");
        QTest::qWait(500);
        if (!view->frameSize().isEmpty()) qFatal("Stale frame after disconnect");
        sample(role, round, "disconnected");
    }
    if (foreground) {
        QTest::qWait(2500);
        sample(role, 3, "disconnected_3s");
    } else {
        tray(true);
        sample(role, 3, "disconnected_tray");
    }
    if (!viewer) {
        if ((child.state() != QProcess::NotRunning && !child.waitForFinished(5000)) ||
            child.exitStatus() != QProcess::NormalExit || child.exitCode()) qFatal("Viewer failed");
        std::cout << child.readAllStandardOutput().replace("\r\n", "\n").constData();
    }
}
}

int main(int argc, char **argv)
{
    // The native run uses an isolated, non-interactive Windows desktop.
    if (qgetenv("QT_QPA_PLATFORM") != "offscreen") {
        const auto name = QStringLiteral("SmartRemote-Memory-%1").arg(GetCurrentProcessId());
        const auto desktop = CreateDesktopW(reinterpret_cast<LPCWSTR>(name.utf16()), nullptr, nullptr,
                                            0, GENERIC_ALL, nullptr);
        if (!desktop || !SetThreadDesktop(desktop)) return 2;
    }
    QGuiApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle("Basic");
    qmlRegisterType<DesktopView>("SmartRemote", 1, 0, "DesktopView");
    qmlRegisterType<DeviceCover>("SmartRemote", 1, 0, "DeviceCover");
    qmlRegisterUncreatableType<Session>("SmartRemote", 1, 0, "Session", "Session");
    qmlRegisterUncreatableType<Updater>("SmartRemote", 1, 0, "Updater", "Updater");
    const auto args = app.arguments();
    foreground = args.value(1) == "foreground" || args.value(1) == "foreground-viewer";
    if ((args.value(1) == "viewer" || args.value(1) == "foreground-viewer") && args.size() == 4) {
        if (foreground) {
            qInstallMessageHandler(trace);
            QLoggingCategory::setFilterRules("smartremote.video.debug=true");
        }
        sessions(true, args[2].toUShort(), args[3].toInt());
        return 0;
    }
    std::printf("role,round,stage,private_MiB,working_set_MiB,peak_working_set_MiB");
    if (foreground) std::printf(",gpu_local_MiB,gpu_nonlocal_MiB,textures,fps,gap_p95_ms,gap_max_ms,rx_p95_ms,first_rx_ms");
    std::puts("");
    if (args.value(1) == "covers") covers();
    else if (args.value(1) == "backlog") backlog();
    else if (foreground || args.value(1) == "auto" || args.value(1) == "cpu") {
        QTcpServer server;
        if (!server.listen(QHostAddress::LocalHost, 0)) return 3;
        const auto port = server.serverPort();
        server.close();
        sessions(false, port, args[1] == "cpu" ? 1 : 0);
    } else return 1;
}
