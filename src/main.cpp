#include "bridge.h"
#include "codec.h"
#include "desktopview.h"
#include "devicecover.h"
#include "session.h"
#include "systemtray.h"
#include "updater.h"
#include <QDir>
#include <QGuiApplication>
#include <QWinEventNotifier>
#include <QEventLoop>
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
bool launchAdministrator(HWND hwnd, HANDLE *child)
{
    // Only relaunch this executable. No credentials, server settings or
    // invitation data cross the Windows elevation prompt.
    const auto path = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    const auto dir = QDir::toNativeSeparators(QCoreApplication::applicationDirPath()).toStdWString();
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | (child ? SEE_MASK_NOCLOSEPROCESS : 0);
    request.lpParameters = child ? L"--admin-window" : L"--standard";
    request.hwnd = hwnd;
    request.lpVerb = L"runas";
    request.lpFile = path.c_str();
    request.lpDirectory = dir.c_str();
    request.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&request)) return false;
    if (child) *child = request.hProcess;
    return true;
}

void restartAsAdministrator(Session &session, QQuickWindow &window)
{
    const auto hwnd = reinterpret_cast<HWND>(window.winId());
    if (session.state() != Session::Idle || session.account()->busy() ||
        !window.isActive() || GetForegroundWindow() != hwnd) return;
    if (!launchAdministrator(hwnd, nullptr)) {
        session.inform(GetLastError() == ERROR_CANCELLED
            ? QStringLiteral("已取消管理员模式，继续以普通权限运行。")
            : QStringLiteral("无法以管理员身份重启，请检查本机权限。当前客户端仍可使用。"));
        return;
    }
    session.account()->disconnectForRestart();
    QCoreApplication::quit();
}
}

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName("Smart Remote");
    QCoreApplication::setApplicationVersion(SMART_REMOTE_VERSION);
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
    const bool adminWindow = app.arguments().contains("--admin-window");
    bool resumeUpdate = app.arguments().contains("--resume-update") && !elevated;
    bool openUpdates = false, declined = false;
    if (!check && !elevated && !adminWindow && !resumeUpdate && !app.arguments().contains("--standard")
        && Session::adminOnStart()) {
        HANDLE child = nullptr;
        if (launchAdministrator(nullptr, &child)) {
            if (!child) return 0;
            const auto release = qScopeGuard([child] { CloseHandle(child); });
            // Keep the original unelevated process idle, without a Session,
            // listener or UI. Only fixed exit codes can request an update.
            QEventLoop wait;
            QWinEventNotifier notifier(child);
            QObject::connect(&notifier, &QWinEventNotifier::activated, &wait, [&] {
                notifier.setEnabled(false);
                wait.quit();
            });
            wait.exec();
            DWORD result = 0;
            if (!GetExitCodeProcess(child, &result)) return 0;
            if (result == Updater::ReturnForPeerUpdate) {
                if (Updater::launchPrepared(GetProcessId(child))) return 0;
                resumeUpdate = true; // retain the old client if the installer cannot start
            } else if (result == Updater::ReturnForUpdate) openUpdates = true;
            else return 0;
        } else declined = true;
    }
    // The unelevated update launcher can wait for the whole session without
    // needing the icon, Quick Controls or any application QML registrations.
    QGuiApplication::setWindowIcon(QIcon(":/src/remote.ico"));
    QQuickStyle::setStyle("Basic");
    qmlRegisterType<DesktopView>("SmartRemote", 1, 0, "DesktopView");
    qmlRegisterType<DeviceCover>("SmartRemote", 1, 0, "DeviceCover");
    qmlRegisterUncreatableType<Session>("SmartRemote", 1, 0, "Session", "Application session");
    qmlRegisterUncreatableType<Updater>("SmartRemote", 1, 0, "Updater", "Application updater");
    Session session;
    session.setElevated(elevated);
    Updater updater(session);
    updater.setHasStandardLauncher(elevated && adminWindow);
    QQmlApplicationEngine engine;
    const auto area = app.primaryScreen()->availableGeometry();
    engine.setInitialProperties({{"visible", !check},
                                 {"updater", QVariant::fromValue(&updater)},
                                 {"width", qBound(858, area.width() - 36, 1060)},
                                 {"height", qBound(540, area.height() - 56, 580)}});
    engine.rootContext()->setContextProperty("session", &session);
    engine.load(QUrl(QStringLiteral("qrc:/qml/Main.qml")));
    if (engine.rootObjects().isEmpty()) return 1;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    auto *view = window ? window->findChild<DesktopView *>("desktopView") : nullptr;
    if (!view) return 2;
    window->setIcon(app.windowIcon());
    if (check) {
        // Smoke-test exactly the binaries and QML imports used in the package.
        // No listener, desktop capture, hotkey or input injection is started.
        if (!lan::initTls()) return 3;
        QImage frame(128, 72, QImage::Format_RGB32);
        frame.fill(Qt::cyan);
        if (codec::decode(codec::encode(frame)).size() != frame.size()) return 4;
        if (QImage(":/qml/mark.svg").isNull() || window->icon().pixmap(32, 32).isNull()) return 5;
        // Synthetic red IDR, identical to VideoTests::softwareDecode.
        const auto idr = QByteArray::fromBase64(
            "AAAAAWdkAAyssgQI2AiAAAADAIAAADxHihUkAAAAAWjrw8siwAAAAWWIhAS//ujJ"
            "/MsrL+PUN7NGKbNJpxzCPR0w6vUco/HkPppnUBn43/tc7vePAAHUAaUkWi+B");
        if (codec::VideoDecoder().decode(idr, false).size() != QSize(128, 128)) return 6;
        audio::PcmBlock pcm{};
        if (!audio::decode(audio::encode(pcm), pcm)) return 7;
        // Exercise the packaged child, restricted handle list and shared
        // frame transport without inspecting the user's desktop.
        if (!elevated && !sr::console::DesktopAgent::testPattern()) return 9;
        return 0;
    }
    updater.markRunning();
    Bridge bridge(session, *view, *window);
    app.setQuitOnLastWindowClosed(false);
    SystemTray tray(session, *window);
    QObject::connect(session.peerUpdate(), &PeerUpdate::restartRequested, &updater, [&] {
        if (!updater.commitRestart()) session.peerUpdate()->installationFailed();
    }, Qt::QueuedConnection);
    if (resumeUpdate) updater.resumeAfterUpdate();
    else session.account()->autoLogin();
    if (declined) session.inform(QStringLiteral("未获得管理员权限，本次以普通模式运行。"));
    if (openUpdates) QMetaObject::invokeMethod(window, "showUpdates", Qt::QueuedConnection);
    updater.startAutomaticChecks();
    if (!elevated) {
        QObject::connect(&session, &Session::adminRestartRequested, window,
                         [&session, window] { restartAsAdministrator(session, *window); });
    }
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &session, &Session::stop);
    return app.exec();
}
