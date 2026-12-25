#include "bridge.h"
#include "codec.h"
#include "desktopview.h"
#include "session.h"
#include "updater.h"
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QScopeGuard>
#include <windows.h>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName("Smart Remote");
    QCoreApplication::setApplicationVersion(SMART_REMOTE_VERSION);
    QGuiApplication::setWindowIcon(QIcon(":/qml/mark.svg"));
    QQuickStyle::setStyle("Basic");
    qmlRegisterType<DesktopView>("SmartRemote", 1, 0, "DesktopView");
    qmlRegisterUncreatableType<Session>("SmartRemote", 1, 0, "Session", "Application session");
    qmlRegisterUncreatableType<Updater>("SmartRemote", 1, 0, "Updater", "Application updater");
    Session session;
    Updater updater(session);
    QQmlApplicationEngine engine;
    const bool check = app.arguments().contains("--self-test");
    const auto area = app.primaryScreen()->availableGeometry();
    engine.setInitialProperties({{"visible", !check},
                                 {"updater", QVariant::fromValue(&updater)},
                                 {"width", qBound(858, area.width() - 36, 1060)},
                                 {"height", qBound(540, area.height() - 56, 700)}});
    engine.rootContext()->setContextProperty("session", &session);
    engine.load(QUrl(QStringLiteral("qrc:/qml/Main.qml")));
    if (engine.rootObjects().isEmpty()) return 1;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    auto *view = window ? window->findChild<DesktopView *>("desktopView") : nullptr;
    if (!view) return 2;
    if (check) {
        // Smoke-test exactly the binaries and QML imports used in the package.
        // No listener, desktop capture, hotkey or input injection is started.
        if (!lan::initTls()) return 3;
        QImage frame(128, 72, QImage::Format_RGB32);
        frame.fill(Qt::cyan);
        if (codec::decode(codec::encode(frame)).size() != frame.size()) return 4;
        if (QImage(":/qml/mark.svg").isNull()) return 5;
        // Synthetic red IDR, identical to VideoTests::softwareDecode.
        const auto idr = QByteArray::fromBase64(
            "AAAAAWdkAAyssgQI2AiAAAADAIAAADxHihUkAAAAAWjrw8siwAAAAWWIhAS//ujJ"
            "/MsrL+PUN7NGKbNJpxzCPR0w6vUco/HkPppnUBn43/tc7vePAAHUAaUkWi+B");
        if (codec::VideoDecoder().decode(idr, false).size() != QSize(128, 128)) return 6;
        audio::PcmBlock pcm{};
        if (!audio::decode(audio::encode(pcm), pcm)) return 7;
        return 0;
    }
    // Multiple clients may run. The per-session marker only tells Setup to wait.
    const HANDLE running = updater.installed()
        ? CreateMutexW(nullptr, FALSE, L"Local\\SmartRemote.Client.69D57CD1") : nullptr;
    const auto releaseMarker = qScopeGuard([&] { if (running) CloseHandle(running); });
    Bridge bridge(session, *view, *window);
    updater.startAutomaticChecks();
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &session, &Session::stop);
    return app.exec();
}
