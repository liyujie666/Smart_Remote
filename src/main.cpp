#include "bridge.h"
#include "codec.h"
#include "desktopview.h"
#include "session.h"
#include "updater.h"
#include <QDir>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QScopeGuard>
#include <windows.h>
#include <shellapi.h>

namespace {
void restartAsAdministrator(Session &session, QQuickWindow &window)
{
    const auto hwnd = reinterpret_cast<HWND>(window.winId());
    if (session.state() != Session::Idle || session.account()->busy() ||
        !window.isActive() || GetForegroundWindow() != hwnd) return;

    // Open only this client, without forwarding arguments, connection codes or
    // an active login. Windows owns the elevation prompt and its cancellation.
    const auto path = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    const auto dir = QDir::toNativeSeparators(QCoreApplication::applicationDirPath()).toStdWString();
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    request.hwnd = hwnd;
    request.lpVerb = L"runas";
    request.lpFile = path.c_str();
    request.lpDirectory = dir.c_str();
    request.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&request)) {
        session.inform(GetLastError() == ERROR_CANCELLED
            ? QStringLiteral("已取消管理员模式，继续以普通权限运行。")
            : QStringLiteral("无法以管理员身份重启，请检查本机权限。当前客户端仍可使用。"));
        return;
    }
    if (session.account()->online()) session.account()->logout();
    QCoreApplication::quit();
}
}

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
    const bool check = app.arguments().contains("--self-test");
    TOKEN_ELEVATION token{};
    DWORD returned = 0;
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenElevation, &token, sizeof(token), &returned)) {
        // Unknown privileges must never allow unattended control.
        if (!check) MessageBoxW(nullptr, L"无法确认当前程序的 Windows 权限，请重新启动。",
                                L"Smart Remote", MB_OK | MB_ICONERROR);
        return 8;
    }
    const bool elevated = token.TokenIsElevated != 0;
    Session session;
    session.setElevated(elevated);
    Updater updater(session);
    QQmlApplicationEngine engine;
    const auto area = app.primaryScreen()->availableGeometry();
    engine.setInitialProperties({{"visible", !check},
                                 {"updater", QVariant::fromValue(elevated ? nullptr : &updater)},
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
    if (!elevated) {
        updater.startAutomaticChecks();
        QObject::connect(&session, &Session::adminRestartRequested, window,
                         [&session, window] { restartAsAdministrator(session, *window); });
    }
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &session, &Session::stop);
    return app.exec();
}
