#include "account.h"
#include "devicecover.h"
#include "bridge.h"
#include "capture.h"
#include "codec.h"
#include "desktopview.h"
#include "directory.h"
#include "identity.h"
#include "nativeinput.h"
#include "punch.h"
#include "relayserver.h"
#include "session.h"
#include "systemtray.h"
#include "testhub.h"
#include "testupdates.h"
#include "updater.h"
#include "video/document.h"
#include "video/adaptive.h"
#include "video/loop.h"
#include "video/still.h"
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlProperty>
#include <QQuickStyle>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QPainter>
#include <QClipboard>
#include <QSettings>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTcpSocket>
#include <QStandardPaths>
#include <QtTest>
#include <atomic>
#include <memory>
#include <vector>
#include <windows.h>
#include <hidusage.h>
#include <d3d11.h>
#include <wrl/client.h>

using wire::Input;
class UiTests final : public QObject {
    Q_OBJECT
public:
    static void initMain()
    {
        // Only the opt-in native caption test needs a visible HWND. Create it
        // on a separate desktop before Qt starts. Never switch the user's desktop.
        if (!qEnvironmentVariableIsSet("SR_TEST_WINDOW_DESKTOP")) return;
        const auto name = QStringLiteral("SmartRemoteTest-%1").arg(GetCurrentProcessId());
        const auto desktop = CreateDesktopW(reinterpret_cast<LPCWSTR>(name.utf16()),
                                             nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        if (!desktop || !SetThreadDesktop(desktop)) qFatal("Cannot isolate the test window");
    }
private:
    static QList<Input> nonMoveInputs(const QSignalSpy &input)
    {
        // Qt can deliver a delayed hover move after either button event.
        QList<Input> result;
        for (const auto &args : input) {
            const auto event = args.first().value<Input>();
            if (event.action != Input::Move) result.append(event);
        }
        return result;
    }

    static void click(QQuickWindow *window, const char *name)
    {
        auto *item = window->findChild<QQuickItem *>(name);
        QVERIFY(item);
        QVERIFY2(item->isVisible() && item->isEnabled(), name);
        QTest::mouseClick(window, Qt::LeftButton, {}, item->mapToScene(item->boundingRect().center()).toPoint());
    }

    static void settings(QQuickWindow *window, const char *name)
    {
        click(window, "settingsButton");
        QTRY_VERIFY(window->findChild<QObject *>("settingsMenu")->property("opened").toBool());
        waitForLayout(window);
        click(window, name);
    }

    static bool popupOpen(QQuickWindow *window, const char *name)
    {
        auto *popup = window->findChild<QObject *>(name);
        return popup && popup->property("opened").toBool();
    }

    static void accountMenu(QQuickWindow *window, const char *name)
    {
        click(window, "accountButton");
        QTRY_VERIFY(window->findChild<QObject *>("accountMenu")->property("opened").toBool());
        waitForLayout(window);
        click(window, name);
    }

    static void preview(QQuickWindow *window, const QString &file)
    {
        if (!qEnvironmentVariableIsSet("SR_SCREENSHOTS")) return;
        QTest::qWait(250);
        QVERIFY(window->grabWindow().save(file));
    }

    static void waitForLayout(QQuickWindow *window)
    {
        // A popup can report opened before Qt has polished and positioned its children.
        QSignalSpy frames(window, &QQuickWindow::frameSwapped);
        window->update();
        QTRY_VERIFY(!frames.isEmpty());
    }

    // ListView delegates are visual children. QObject::findChild can miss them.
    static QQuickItem *deviceAction(QQuickItem *item, const QString &name)
    {
        if (!item->isVisible()) return nullptr;
        if (item->objectName() == name) return item;
        for (auto *child : item->childItems())
            if (auto *result = deviceAction(child, name)) return result;
        return nullptr;
    }

    static void selectAction(QQuickWindow *window, const QString &name)
    {
        // A peer can finish locally just before the hub pushes its idle state.
        // Busy status refreshes may recreate the entire delegate.
        QTRY_VERIFY(deviceAction(window->contentItem(), name) &&
                    deviceAction(window->contentItem(), name)->isEnabled());
        auto *item = deviceAction(window->contentItem(), name);
        const auto point = item->mapToScene(item->boundingRect().center()).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, {}, point);
    }
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setApplicationVersion(SMART_REMOTE_VERSION);
        QGuiApplication::setWindowIcon(QIcon(":/src/remote.ico"));
        QQuickStyle::setStyle("Basic");
        qmlRegisterType<DesktopView>("SmartRemote", 1, 0, "DesktopView");
        qmlRegisterType<DeviceCover>("SmartRemote", 1, 0, "DeviceCover");
        qmlRegisterUncreatableType<Session>("SmartRemote", 1, 0, "Session", "Application session");
        qmlRegisterUncreatableType<Updater>("SmartRemote", 1, 0, "Updater", "Application updater");
    }

    void letterboxAndEdges()
    {
        DesktopView view;
        view.setSize({1000, 700});
        QVERIFY(!view.toDesktop({0, 0}));
        view.present(QImage(1600, 800, QImage::Format_RGB32));
        QCOMPARE(view.imageRect(), QRectF(0, 100, 1000, 500));
        QVERIFY(!view.toDesktop({500, 99}));
        QCOMPARE(*view.toDesktop({0, 100}), QPoint(0, 0));
        QCOMPARE(*view.toDesktop({999, 599}), QPoint(65535, 65535));
        QCOMPARE(*view.toDesktop({1100, 0}, true), QPoint(65535, 0));
        view.setSize({1000, 500});
        QCOMPARE(view.imageRect(), view.boundingRect());
        QCOMPARE(*view.toDesktop({0, 0}), QPoint(0, 0));
        QCOMPARE(*view.toDesktop({999, 499}), QPoint(65535, 65535));
        QCOMPARE(*view.toDesktop({499.5, 249.5}), QPoint(32768, 32768));
        view.setSize({1000, 700});
        QVERIFY(!view.toDesktop({0, 0}));
    }

    void nativeDesktopAlignment()
    {
        DesktopView view;
        view.present(QImage(1920, 1080, QImage::Format_RGB32));
        view.setSize({1921, 1080});
        QCOMPARE(view.imageRect(), QRectF(0, 0, 1920, 1080));
        QCOMPARE(*view.toDesktop({1919, 1079}), QPoint(65535, 65535));
        QVERIFY(!view.toDesktop({1920.5, 500}));
        // Fractional toolbar origin. Round both physical edges, otherwise
        // rounding the available height alone would clip the last row.
        view.setY(101.5);
        view.setSize({1920, 1079.75});
        QCOMPARE(view.imageRect().height(), 1079.75);
        view.setSize({1920, 1080.25});
        QCOMPARE(view.imageRect(), QRectF(0, 0.5, 1920, 1080));
    }

    void captureInitialization()
    {
        // Allocate the native output and buffers only. Never read screen pixels.
        DesktopCapture source;
        QVERIFY(source.backend() != DesktopCapture::Backend::Unavailable);
        qInfo() << "Native capture initialized:"
                << (source.backend() == DesktopCapture::Backend::Dxgi ? "DXGI" : "GDI");
    }

    void windowsMouseRegistration()
    {
        if (!qEnvironmentVariableIsSet("SR_TEST_WINDOW_DESKTOP")
            || QGuiApplication::platformName() != "windows") QSKIP("Requires an isolated Windows desktop");
        QQuickWindow window;
        const auto hwnd = reinterpret_cast<HWND>(window.winId());
        const auto registered = [hwnd] {
            RAWINPUTDEVICE devices[16]{};
            UINT count = UINT(std::size(devices));
            if (GetRegisteredRawInputDevices(devices, &count, sizeof(RAWINPUTDEVICE)) == UINT(-1))
                return -1;
            for (UINT i = 0; i < count; ++i) {
                const auto &device = devices[i];
                if (device.usUsagePage == HID_USAGE_PAGE_GENERIC && device.usUsage == HID_USAGE_GENERIC_MOUSE)
                    return device.hwndTarget == hwnd && device.dwFlags == RIDEV_INPUTSINK ? 1 : -1;
            }
            return 0;
        };
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        DesktopView view;
        Bridge bridge(host, view, window, {}, [](const Input &) { return false; });
        for (bool control : {false, true}) {
            host.host("127.0.0.1");
            Session viewer(loop, host.listeningPort());
            viewer.join("127.0.0.1", host.code());
            QTRY_COMPARE(host.state(), Session::Authorizing);
            QCOMPARE(registered(), 0);
            host.approve(control);
            QCOMPARE(host.state(), Session::Sharing);
            QCOMPARE(registered(), int(control));
            // Stop synchronously before the first capture timer can run.
            host.stop();
            QCOMPARE(registered(), 0);
        }
    }

    void windowsClientCaption()
    {
        if (QGuiApplication::platformName() != "windows") QSKIP("Requires the native Qt Windows plugin");
        Session host({{QHostAddress::LocalHost, 8}}, 0);
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"visible", false}});
        engine.rootContext()->setContextProperty("session", &host);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        const auto hwnd = reinterpret_cast<HWND>(window->winId());
        QVERIFY(!IsWindowVisible(hwnd));
        const int screenWidth = GetSystemMetrics(SM_CXSCREEN);
        const int screenHeight = GetSystemMetrics(SM_CYSCREEN);
        // Use the actual Qt frame with no user input and no visible window.
        QVERIFY(SetWindowPos(hwnd, nullptr, 0, 40, screenWidth, 500, SWP_NOZORDER | SWP_NOACTIVATE));
        RECT frame{};
        POINT client{};
        QVERIFY(GetWindowRect(hwnd, &frame) && ClientToScreen(hwnd, &client));
        const int y = (frame.top + client.y) / 2;
        QMap<int, QList<int>> regions;
        for (int x = frame.left; x < frame.right; ++x)
            regions[int(DefWindowProcW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(x, y)))].append(x);
        QList<int> actions;
        NativeInput input([](const Input &) { return false; },
                          [&](int, int) { return quintptr(hwnd); },
                          [&](quintptr id, int action) {
                              actions.append(action);
                              return id == quintptr(hwnd);
                          });
        for (int hit : {HTMINBUTTON, HTMAXBUTTON, HTCLOSE, HTCAPTION}) {
            const auto xs = regions.value(hit);
            QVERIFY(!xs.isEmpty());
            const int x = xs.at(xs.size() / 2);
            const auto axis = [](int n, int size) { return quint16((qint64(n) * 65536 + size - 1) / size); };
            QVERIFY(input.apply({Input::Down, 1, axis(x, screenWidth), axis(y, screenHeight)}));
            const auto upY = axis(y + (hit == HTCAPTION ? 25 : 0), screenHeight);
            QVERIFY(input.apply({Input::Up, 1, axis(x, screenWidth), upY}));
        }
        QCOMPARE(actions, (QList<int>{SC_MINIMIZE, SC_MAXIMIZE, SC_CLOSE}));
        RECT after{};
        QVERIFY(GetWindowRect(hwnd, &after));
        QCOMPARE(after.top, frame.top + 25);
        QVERIFY(!IsWindowVisible(hwnd));
        auto *view = window->findChild<DesktopView *>("desktopView");
        QVERIFY(view && view->window() == window);
        QCOMPARE(view->physicalScreenSize(window->screen()->name(), {}), QSize(screenWidth, screenHeight));
        QCOMPARE(DisplayMode().currentPixels(), QSize(screenWidth, screenHeight));
    }

    void visibleWindowsCaption()
    {
        if (!qEnvironmentVariableIsSet("SR_TEST_WINDOW_DESKTOP")
            || QGuiApplication::platformName() != "windows") QSKIP("Requires an isolated Windows desktop");
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.setElevated(true);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &host);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        window->setGeometry(40, 64, 858, 540);
        const auto hwnd = reinterpret_cast<HWND>(window->winId());
        QTRY_VERIFY(IsWindowVisible(hwnd));
        for (const auto size : {ICON_SMALL, ICON_BIG}) {
            const auto icon = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, size, 0));
            QVERIFY(icon);
            const auto image = QImage::fromHICON(icon);
            QVERIFY(!image.isNull());
            const auto tile = image.pixelColor(image.width() / 4, image.height() / 4);
            QVERIFY(tile.alpha() > 240 && tile.green() > 120 && tile.blue() > 150 && tile.red() < 60);
        }
        int injected = 0;
        NativeInput input([&](const Input &) { ++injected; return true; },
                          [](int x, int y) { return quintptr(WindowFromPoint({x, y})); });
        connect(&host, &Session::inputReceived, this, [&](const Input &in) { QVERIFY(input.apply(in)); });
        connect(&host, &Session::releaseRequested, this, [&] { input.release(); });
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        // Aim at the visual centers of the three standard Windows 11 buttons,
        // independently of the APIs used by the host to interpret the click.
        const auto clickCaption = [&](int fromRight) {
            POINT origin{};
            RECT area{};
            QVERIFY(ClientToScreen(hwnd, &origin) && GetClientRect(hwnd, &area));
            const int dpi = GetDpiForWindow(hwnd);
            const int x = origin.x + area.right - MulDiv(46 * fromRight + 23, dpi, 96);
            const int y = origin.y - MulDiv(14, dpi, 96);
            const auto axis = [](int n, int size) { return quint16((qint64(n) * 65536 + size - 1) / size); };
            const auto u = axis(x, GetSystemMetrics(SM_CXSCREEN));
            const auto v = axis(y, GetSystemMetrics(SM_CYSCREEN));
            QCOMPARE(GetAncestor(WindowFromPoint({x, y}), GA_ROOT), hwnd);
            const Input down{Input::Down, 1, u, v};
            QCOMPARE(input.panelAction(down), NativeInput::PanelAction::Forward);
            viewer.sendInput(down);
            viewer.sendInput({Input::Up, 1, u, v});
        };
        clickCaption(1);
        QTRY_VERIFY(IsZoomed(hwnd));
        QTRY_COMPARE(window->visibility(), QWindow::Maximized);
        clickCaption(1);
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
        clickCaption(2);
        QTRY_VERIFY(IsIconic(hwnd));
        QTRY_COMPARE(window->visibility(), QWindow::Minimized);
        QCOMPARE(host.state(), Session::Sharing);
        window->showNormal();
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
        window->setProperty("trayAvailable", true);
        clickCaption(0);
        QTRY_VERIFY(!window->isVisible());
        QCOMPARE(host.exitRemaining(), 0);
        QCOMPARE(host.state(), Session::Sharing);
        QCOMPARE(viewer.state(), Session::Viewing);
        QVERIFY(QMetaObject::invokeMethod(window, "showFromTray"));
        QTRY_VERIFY(IsWindowVisible(hwnd));
        // Without a usable tray icon, keep the guarded exit fallback.
        window->setProperty("trayAvailable", false);
        clickCaption(0);
        auto *prompt = window->findChild<QObject *>("exitConfirmation");
        QVERIFY(prompt);
        QTRY_VERIFY(prompt->property("opened").toBool());
        QVERIFY(window->isVisible());
        QCOMPARE(host.state(), Session::Sharing);
        click(window, "cancelExit");
        QTRY_COMPARE(host.exitRemaining(), 0);
        clickCaption(0);
        QTRY_VERIFY(prompt->property("opened").toBool());
        click(window, "confirmExit");
        QTRY_VERIFY(!window->isVisible());
        QTRY_COMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QCOMPARE(injected, 0);
    }

    void windowsTrayRegistration()
    {
        if (!qEnvironmentVariableIsSet("SR_TEST_SHELL_TRAY")) QSKIP("Opt-in notification area check");
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"visible", false}});
        engine.rootContext()->setContextProperty("session", &session);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        std::atomic<bool> added{false}, version4{false}, removed{false};
        {
            SystemTray tray(session, *window, [&](DWORD op, NOTIFYICONDATAW *data) {
                const bool ok = Shell_NotifyIconW(op, data);
                if (op == NIM_ADD) added = ok;
                if (op == NIM_SETVERSION) version4 = ok;
                if (op == NIM_DELETE) removed = ok;
                return ok;
            });
            QTRY_VERIFY(window->property("trayAvailable").toBool());
            QVERIFY(added && version4);
            QVERIFY(!window->isVisible());
        }
        QVERIFY(removed);
    }

    void trayAndExitConfirmation()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &host);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        auto *dialog = window->findChild<QObject *>("exitConfirmation");
        QVERIFY(dialog);
        QTRY_VERIFY(window->isExposed());
        std::atomic<HWND> owner{nullptr};
        std::atomic<UINT> msg{0};
        std::atomic<bool> present{false}, controlled{false}, shellAvailable{true};
        // Exercise the real Win32 message loop and callbacks without placing
        // an icon or opening a menu in the user's notification area.
        auto tray = std::make_unique<SystemTray>(host, *window,
            [&](DWORD operation, NOTIFYICONDATAW *data) -> bool {
                if (operation == NIM_DELETE) { present = false; return true; }
                if (!shellAvailable) { present = false; return false; }
                if (operation == NIM_MODIFY && !present) return false;
                if (operation == NIM_ADD || operation == NIM_MODIFY) {
                    msg = data->uCallbackMessage;
                    owner = data->hWnd;
                    controlled = QString::fromWCharArray(data->szTip).contains("被远程控制");
                    present = data->hIcon && IsWindow(data->hWnd);
                }
                return present;
            });
        QTRY_VERIFY(window->property("trayAvailable").toBool() && present.load());
        click(window, "settingsButton");
        QTRY_VERIFY(window->findChild<QObject *>("settingsMenu")->property("opened").toBool());
        waitForLayout(window);
        click(window, "trayButton");
        QTRY_VERIFY(!window->isVisible());
        QVERIFY(PostMessageW(owner, msg, 0, MAKELPARAM(NIN_SELECT, 1)));
        QTRY_VERIFY(window->isVisible());
        tray->hideRequested();
        QTRY_VERIFY(!window->isVisible());
        const auto taskbar = RegisterWindowMessageW(L"TaskbarCreated");
        shellAvailable = false;
        QVERIFY(PostMessageW(owner, taskbar, 0, 0));
        QTRY_VERIFY(!window->property("trayAvailable").toBool() && window->isVisible());
        tray->hideRequested();
        QVERIFY(window->isVisible());
        shellAvailable = true;
        QVERIFY(PostMessageW(owner, taskbar, 0, 0));
        QTRY_VERIFY(window->property("trayAvailable").toBool() && present.load());
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        tray->hideRequested();
        QVERIFY(!window->isVisible());
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QTRY_VERIFY(window->isVisible());
        tray->hideRequested();
        QVERIFY(window->isVisible());
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QTRY_VERIFY(controlled.load());
        QSignalSpy quit(&engine, &QQmlEngine::quit);
        QVERIFY(!window->close());
        QVERIFY(!window->isVisible());
        QCOMPARE(quit.count(), 0);
        QCOMPARE(host.exitRemaining(), 0);
        QCOMPARE(host.state(), Session::Sharing);
        QSignalSpy input(&host, &Session::inputReceived);
        viewer.sendInput({Input::Move, 0, 24, 18});
        QTRY_COMPARE(input.count(), 1);
        // Like Windows SendInput, deliver the click after TLS dispatch.
        // QTest mouse helpers pump events and can otherwise destroy a socket
        // while its readyRead handler is still on the stack.
        connect(&host, &Session::inputReceived, window, [window](const Input &event) {
            const QPoint point(event.x, event.y);
            if (event.action == Input::Down) QTest::mousePress(window, Qt::LeftButton, {}, point);
            if (event.action == Input::Up) QTest::mouseRelease(window, Qt::LeftButton, {}, point);
        }, Qt::QueuedConnection);
        const auto remoteClick = [&](const char *name) {
            auto *item = window->findChild<QQuickItem *>(name);
            QVERIFY(item && item->isVisible());
            const auto p = item->mapToScene(item->boundingRect().center()).toPoint();
            viewer.sendInput({Input::Down, 1, quint16(p.x()), quint16(p.y())});
            viewer.sendInput({Input::Up, 1, quint16(p.x()), quint16(p.y())});
        };
        tray->exitRequested();
        QTRY_VERIFY(dialog->property("opened").toBool() && window->isVisible());
        QVERIFY(host.exitRemaining() > 0);
        waitForLayout(window);
        preview(window, "exit-confirmation.png");
        tray->exitRequested();
        QVERIFY(host.exitRemaining() > 0);
        QCOMPARE(host.state(), Session::Sharing);
        QCOMPARE(viewer.state(), Session::Viewing);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(host.exitRemaining(), 0);
        tray->exitRequested();
        QTRY_VERIFY(dialog->property("opened").toBool());
        waitForLayout(window);
        remoteClick("exitToTray");
        QTRY_VERIFY(!window->isVisible());
        QCOMPARE(host.exitRemaining(), 0);
        QCOMPARE(host.state(), Session::Sharing);
        QEvent quitEvent(QEvent::Quit);
        QCoreApplication::sendEvent(QCoreApplication::instance(), &quitEvent);
        QTRY_VERIFY(window->isVisible() && dialog->property("opened").toBool());
        waitForLayout(window);
        remoteClick("cancelExit");
        QTRY_COMPARE(host.exitRemaining(), 0);
        QCOMPARE(host.state(), Session::Sharing);
        tray->exitRequested();
        QTRY_VERIFY(dialog->property("opened").toBool());
        waitForLayout(window);
        remoteClick("confirmExit");
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QCOMPARE(host.state(), Session::Idle);
        QCOMPARE(quit.count(), 1);
        QTRY_VERIFY(!window->isVisible());
        tray.reset();
        QVERIFY(!present && !IsWindow(owner));
    }

    void idleTrayExit()
    {
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &session);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QSignalSpy quit(&engine, &QQmlEngine::quit);
        window->setProperty("trayAvailable", true);
        QVERIFY(!window->close());
        QVERIFY(!window->isVisible());
        QCOMPARE(quit.count(), 0);
        QVERIFY(QMetaObject::invokeMethod(window, "showFromTray"));
        QTRY_VERIFY(window->isVisible());
        window->showMaximized();
        QTRY_COMPARE(window->visibility(), QWindow::Maximized);
        QVERIFY(!window->close());
        QCOMPARE(quit.count(), 0);
        QVERIFY(QMetaObject::invokeMethod(window, "showFromTray"));
        QTRY_COMPARE(window->visibility(), QWindow::Maximized);
        QVERIFY(QMetaObject::invokeMethod(window, "requestAppExit"));
        QTRY_COMPARE(quit.size(), 1);
        QCOMPARE(session.exitRemaining(), 0);
    }

    void idleTrayReleasesGraphics()
    {
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        QQmlEngine engine;
        QQmlComponent glyph(&engine, QUrl("qrc:/qml/Glyph.qml"));
        QVERIFY2(glyph.isReady(), qPrintable(glyph.errorString()));
        QQuickWindow window;
        window.resize(96, 48);
        window.setColor(Qt::white);
        for (int i = 0; i < 2; ++i) {
            auto *icon = qobject_cast<QQuickItem *>(glyph.createWithInitialProperties({
                {"name", i == 0 ? "person" : "phone"}, {"ink", QColor(Qt::black)},
                {"x", 48 * i}, {"width", 48}
            }));
            QVERIFY2(icon, qPrintable(glyph.errorString()));
            icon->setParent(window.contentItem());
            icon->setParentItem(window.contentItem());
        }
        // A surviving QML item can have an empty Shape after scene graph teardown.
        // Check both the account and device glyphs in the actual rendered frame.
        const auto hasIcons = [&] {
            const QImage frame = window.grabWindow();
            int ink[2]{};
            for (int y = 0; y < frame.height(); ++y)
                for (int x = 0; x < frame.width(); ++x)
                    if (qGray(frame.pixel(x, y)) < 128) ++ink[x >= frame.width() / 2];
            return ink[0] > 30 && ink[1] > 30;
        };
        DesktopView view(window.contentItem());
        Bridge bridge(session, view, window, [](QString &, bool, bool) { return QImage(); },
                      [](const Input &) { return false; });
        window.show();
        QTRY_VERIFY(window.isExposed());
        waitForLayout(&window);
        QVERIFY(hasIcons());
        window.hide();
        QVERIFY(window.isPersistentGraphics() && window.isPersistentSceneGraph());
        QTRY_VERIFY(!window.isPersistentGraphics() && !window.isPersistentSceneGraph());
        window.show();
        QTRY_VERIFY(window.isExposed() && window.isPersistentGraphics() && window.isPersistentSceneGraph());
        waitForLayout(&window);
        QVERIFY(hasIcons());
    }

    void pointerPolicy()
    {
        using Source = DesktopCapture::Backend;
        using Action = DesktopCapture::PointerAction;
        for (bool separate : {false, true}) {
            QCOMPARE(DesktopCapture::pointerAction(Source::Gdi, false, separate), Action::Keep);
            QCOMPARE(DesktopCapture::pointerAction(Source::Gdi, true, separate), Action::Overlay);
        }
        QCOMPARE(DesktopCapture::pointerAction(Source::Dxgi, false, true), Action::Keep);
        QCOMPARE(DesktopCapture::pointerAction(Source::Dxgi, false, false), Action::Recapture);
        QCOMPARE(DesktopCapture::pointerAction(Source::Dxgi, true, true), Action::Overlay);
        QCOMPARE(DesktopCapture::pointerAction(Source::Dxgi, true, false), Action::Keep);
    }

    void releaseOnlyHeld()
    {
        QList<Input> log;
        NativeInput sink([&](const Input &in) { log.append(in); return true; });
        sink.apply({Input::KeyUp, 83});
        sink.apply({Input::Up, 3});
        QVERIFY(log.isEmpty());
        sink.apply({Input::KeyDown, 0xa3, 0, 0, 1});
        sink.apply({Input::KeyDown, 0xa3, 0, 0, 1});
        sink.apply({Input::Down, 2, 34000, 200});
        QCOMPARE(log.size(), 4);
        QCOMPARE(log[2].action, Input::Move);
        sink.release();
        sink.release();
        QCOMPARE(log.size(), 6);
        QCOMPARE(log[4].action, Input::KeyUp);
        QCOMPARE(log[4].value, 1);
        QCOMPARE(log[5].action, Input::Up);
        QCOMPARE(log[5].code, 2);
    }

    void mainWindow()
    {
        Session session({{QHostAddress("192.168.1.28"), 24}}, wire::Port);
        TestUpdateNetwork network;
        network.status = 404;
        Updater updater(session, &network);
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"updater", QVariant::fromValue(&updater)}});
        engine.rootContext()->setContextProperty("session", &session);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(window->findChild<DesktopView *>("desktopView"));
        for (const auto *name : {"adminPanel", "preferences", "streamSettings", "deviceBook",
                                 "updatePanel", "deviceDialog", "trustedDevices", "fileTransferDialog"})
            QVERIFY2(!window->findChild<QObject *>(name), name);
        QTest::qWait(200);
        QVERIFY(!window->findChild<QQuickItem *>("lanMode")->isVisible());
        QVERIFY(!window->findChild<QQuickItem *>("accountPin")->isVisible());
        window->findChild<QObject *>("accountName")->setProperty("text", "个人笔记本");
        window->setProperty("trayAvailable", true);
        waitForLayout(window);
        preview(window, "main.png");
        click(window, "settingsButton");
        waitForLayout(window);
        preview(window, "menu.png");
        click(window, "securityButton");
        QTRY_VERIFY(window->findChild<QObject *>("preferences")->property("opened").toBool());
        waitForLayout(window);
        click(window, "closePreferences");
        QTRY_VERIFY(!window->findChild<QObject *>("preferences"));
        settings(window, "generalButton");
        QTRY_VERIFY(window->findChild<QObject *>("preferences")->property("opened").toBool());
        const bool statsBefore = session.showStreamStats();
        const auto restore = qScopeGuard([&] { session.setShowStreamStats(statsBefore); });
        waitForLayout(window);
        preview(window, "general.png");
        click(window, "showStreamStats");
        QTRY_COMPARE(session.showStreamStats(), !statsBefore);
        Session reloaded({{QHostAddress::LocalHost, 8}}, 0);
        QCOMPARE(reloaded.showStreamStats(), !statsBefore);
        click(window, "showStreamStats");
        QCOMPARE(session.showStreamStats(), statsBefore);
        click(window, "closePreferences");
        window->resize(window->minimumSize());
        QTest::qWait(80);
        preview(window, "minimum.png");
        settings(window, "updateButton");
        QTRY_COMPARE(updater.phase(), Updater::Failed);
        QTRY_VERIFY(window->findChild<QObject *>("updatePanel")->property("visible").toBool());
        waitForLayout(window);
        preview(window, "update-error.png");
        click(window, "closeUpdate");
        QTRY_VERIFY(!window->findChild<QObject *>("updatePanel"));
        settings(window, "advancedButton");
        QTRY_VERIFY(window->findChild<QQuickItem *>("hostButton")->isVisible());
        preview(window, "lan.png");
        click(window, "relayMode");
        QTRY_VERIFY(window->findChild<QQuickItem *>("relaySecret")->isVisible());
        preview(window, "relay.png");
        click(window, "deviceButton");
        QTRY_VERIFY(window->findChild<QObject *>("deviceBook")->property("visible").toBool());
        preview(window, "devices.png");
        click(window, "closeDeviceBook");
        click(window, "backHome");
        settings(window, "mediaButton");
        QTRY_VERIFY(window->findChild<QObject *>("streamSettings")->property("visible").toBool());
        window->findChild<QObject *>("displayMode")->setProperty("currentIndex", 1);
        window->findChild<QObject *>("resolution")->setProperty("currentIndex", 2);
        window->findChild<QObject *>("fpsLimit")->setProperty("currentIndex", 5);
        preview(window, "settings.png");
        click(window, "applyVideo");
        QVERIFY(session.property("followDisplay").toBool());
        QCOMPARE(session.targetHeight(), 1440);
        QCOMPARE(session.targetFps(), 144);
        settings(window, "advancedButton");
        click(window, "lanMode");
        click(window, "advancedHelp");
        QTRY_VERIFY(window->findChild<QObject *>("help")->property("visible").toBool());
        preview(window, "help.png");
    }

    void windowsStartupPreference()
    {
        // Exercise the actual toggle without changing the Windows login environment.
        QVERIFY(QStandardPaths::isTestModeEnabled());
        QSettings run(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                      + "/startup-test.ini", QSettings::IniFormat);
        run.clear();
        const auto cleanup = qScopeGuard([&] { run.clear(); run.sync(); });
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session session(loop, 0);
        const auto admin = Session::adminOnStart();
        QVERIFY(!session.startWithWindows());
        TestUpdateNetwork network;
        Updater updater(session, &network);
        updater.m_runtime = QByteArray(32, 'x'); // Show all installed-client options.
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"updater", QVariant::fromValue(&updater)}});
        engine.rootContext()->setContextProperty("session", &session);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        window->resize(window->minimumSize());
        QTRY_VERIFY(window->isExposed());
        settings(window, "generalButton");
        auto *panel = window->findChild<QObject *>("preferences");
        auto *box = window->findChild<QQuickItem *>("startWithWindows");
        QVERIFY(panel && box);
        QTRY_VERIFY(panel->property("opened").toBool());
        waitForLayout(window);
        QVERIFY(panel->property("height").toReal() <= window->height());
        QVERIFY(!box->property("checked").toBool());
        QVERIFY(!run.contains("SmartRemote"));
        preview(window, "startup.png");
        click(window, "startWithWindows");
        QVERIFY(box->property("checked").toBool());
        QCOMPARE(run.value("SmartRemote").toString(),
                 "\"" + QDir::toNativeSeparators(QCoreApplication::applicationFilePath()) + "\" --standard");
        QCOMPARE(Session::adminOnStart(), admin);
        Session reopened(loop, 0);
        QVERIFY(reopened.startWithWindows());
        click(window, "startWithWindows");
        QVERIFY(!reopened.startWithWindows());
        QVERIFY(!run.contains("SmartRemote"));
        run.setValue("SmartRemote", "another.exe");
        click(window, "startWithWindows");
        QVERIFY(!box->property("checked").toBool());
        QVERIFY(!box->property("errorText").toString().isEmpty());
        QCOMPARE(run.value("SmartRemote").toString(), QString("another.exe"));
        click(window, "closePreferences");
        run.clear();
        session.host("127.0.0.1");
        QCOMPARE(session.state(), Session::Listening);
        QVERIFY(!session.setStartWithWindows(true).isEmpty());
        QVERIFY(!session.startWithWindows());
    }

    void adminModeRequiresLocalConfirmation()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session session(loop, 0);
        TestUpdateNetwork network;
        Updater updater(session, &network);
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"updater", QVariant::fromValue(&updater)}});
        engine.rootContext()->setContextProperty("session", &session);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        window->resize(window->minimumSize());
        QTRY_VERIFY(window->isExposed());
        QSignalSpy requests(&session, &Session::adminRestartRequested); // No OS launcher in tests.
        QVERIFY(!window->findChild<QObject *>("adminPanel"));
        settings(window, "generalButton");
        QTRY_VERIFY(window->findChild<QObject *>("preferences")->property("opened").toBool());
        click(window, "adminButton");
        QTRY_VERIFY(popupOpen(window, "adminPanel"));
        preview(window, "admin-mode.png");
        click(window, "cancelAdmin");
        QTRY_VERIFY(!window->findChild<QObject *>("adminPanel"));
        QCOMPARE(requests.size(), 0);
        settings(window, "generalButton");
        QTRY_VERIFY(window->findChild<QObject *>("preferences")->property("opened").toBool());
        click(window, "adminButton");
        QTRY_VERIFY(popupOpen(window, "adminPanel"));
        click(window, "confirmAdmin");
        QCOMPARE(requests.size(), 1);
        session.setElevated(true);
        session.requestAdminRestart();
        QCOMPARE(requests.size(), 1);
        QTRY_VERIFY(!window->findChild<QQuickItem *>("adminBadge"));
        settings(window, "generalButton");
        waitForLayout(window);
        QVERIFY(window->findChild<QQuickItem *>("adminBadge")->isVisible());
        QVERIFY(!window->findChild<QQuickItem *>("updateButton")->isVisible());
        QVERIFY(!window->findChild<QQuickItem *>("adminButton")->isVisible());
        click(window, "closePreferences");
        session.host("127.0.0.1");
        Session viewer(loop, session.listeningPort());
        viewer.join("127.0.0.1", session.code());
        QTRY_COMPARE(session.state(), Session::Authorizing);
        QVERIFY(window->findChild<QQuickItem *>("authorizationHint")->property("text").toString().contains("管理员"));
        preview(window, "admin-consent.png");
        click(window, "allowControl");
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        viewer.stop();
        QTRY_COMPARE(session.state(), Session::Idle);
    }

    void confirmUpdates()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_RELEASE_DIR")) QSKIP("Run with build.ps1 -Installer");
        QCoreApplication::setApplicationVersion("0.0.1");
        const auto restore = qScopeGuard([] { QCoreApplication::setApplicationVersion(SMART_REMOTE_VERSION); });
        Session session({{QHostAddress::LocalHost, 8}}, 0);
        TestUpdateNetwork network;
        network.body = releaseFile("SmartRemote-Windows-x64.json");
        Updater updater(session, &network);
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{"updater", QVariant::fromValue(&updater)}});
        engine.rootContext()->setContextProperty("session", &session);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        window->resize(window->minimumSize());
        QTRY_VERIFY(window->isExposed());
        updater.check();
        QTRY_COMPARE(updater.phase(), Updater::Available);
        waitForLayout(window);
        settings(window, "updateOffer");
        waitForLayout(window);
        preview(window, "update-offer.png");
        click(window, "closeUpdate");
        QCOMPARE(network.requests.size(), 1);
        QCOMPARE(updater.phase(), Updater::Available);
        network.body = releaseFile("SmartRemote-Setup-x64.exe");
        settings(window, "updateOffer");
        waitForLayout(window);
        click(window, "updateAction");
        QVERIFY2(updater.phase() != Updater::Failed, qPrintable(updater.error()));
        QTRY_COMPARE(updater.phase(), Updater::Ready);
        waitForLayout(window);
        preview(window, "update-ready.png");
        click(window, "closeUpdate");
        QCOMPARE(updater.phase(), Updater::Available);
        QCOMPARE(network.requests.size(), 2);
    }

    void peerUpdateFlow()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.peerUpdate()->m_localVersion = "0.8.0";
        TestUpdateNetwork network;
        network.delay = 5000;
        Updater updater(host, &network);
        updater.m_allowPeerUpdates = true;
        updater.m_runtime = QByteArray(32, 'x');
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        viewer.peerUpdate()->m_localVersion = "0.8.1";
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &viewer);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        auto *desktop = window->findChild<DesktopView *>("desktopView");
        auto *offer = window->findChild<QQuickItem *>("peerUpdateOffer");
        auto *overlay = window->findChild<QQuickItem *>("peerUpdateOverlay");
        QVERIFY(desktop && offer && overlay);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_VERIFY(offer->isVisible());
        QVERIFY(!overlay->isVisible() && desktop->interactive());
        QImage frame(1280, 720, QImage::Format_RGB32);
        frame.fill(QColor("#35518d"));
        desktop->present(frame);
        waitForLayout(window);
        preview(window, "peer-update-offer.png");
        click(window, "deferPeerUpdate");
        QTRY_VERIFY(!offer->isVisible());
        click(window, "showPeerUpdate");
        QTRY_VERIFY(offer->isVisible());
        QVERIFY(network.requests.isEmpty());
        click(window, "toggleFullscreen");
        QTRY_COMPARE(window->visibility(), QWindow::FullScreen);
        waitForLayout(window);
        click(window, "updatePeer");
        QTRY_VERIFY(overlay->isVisible() && !desktop->interactive());
        QTRY_COMPARE(network.requests.size(), 1);
        QCOMPARE(window->findChild<QObject *>("peerUpdateTitle")->property("text").toString(),
                 QString("被控端版本更新中"));
        QVERIFY(!window->findChild<QQuickItem *>("streamStats")->isVisible());
        waitForLayout(window);
        preview(window, "peer-updating.png");
        host.peerUpdate()->cancel();
        QTRY_VERIFY(!overlay->isVisible() && desktop->interactive());
        QCOMPARE(viewer.state(), Session::Viewing);
        QCOMPARE(window->visibility(), QWindow::FullScreen);
        waitForLayout(window);
        click(window, "updatePeer");
        QTRY_VERIFY(overlay->isVisible());
        waitForLayout(window);
        click(window, "stopPeerUpdate");
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(!overlay->isVisible() && !offer->isVisible());
    }

    void fullscreenUpdateReconnect_data()
    {
        QTest::addColumn<bool>("rollback");
        QTest::newRow("updated") << false;
        QTest::newRow("rolled back") << true;
    }

    void fullscreenUpdateReconnect()
    {
        if (qEnvironmentVariableIsEmpty("SR_TEST_RELEASE_DIR")) QSKIP("Run with build.ps1 -Installer");
        QFETCH(bool, rollback);
        const auto manifest = releaseFile("SmartRemote-Windows-x64.json");
        const auto release = updates::parseManifest(manifest);
        QVERIFY(release);
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.peerUpdate()->m_localVersion = "0.0.1";
        TestUpdateNetwork network;
        network.replies = {manifest, releaseFile("SmartRemote-Update-x64.exe")};
        Updater updater(host, &network);
        updater.m_allowPeerUpdates = true;
        updater.m_runtime = release->runtime;
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        viewer.peerUpdate()->m_localVersion = release->version;
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &viewer);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        auto *desktop = window->findChild<DesktopView *>("desktopView");
        auto *overlay = window->findChild<QQuickItem *>("peerUpdateOverlay");
        QVERIFY(desktop && overlay);
        Bridge bridge(viewer, *desktop, *window, [](QString &, bool, bool) { return QImage(); },
                      [](const Input &) { return true; });
        QSignalSpy restart(host.peerUpdate(), &PeerUpdate::restartRequested);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_VERIFY(viewer.peerUpdate()->available());
        click(window, "toggleFullscreen");
        QTRY_COMPARE(window->visibility(), QWindow::FullScreen);
        waitForLayout(window);
        click(window, "updatePeer");
        QTRY_COMPARE(restart.count(), 1);
        QVERIFY(overlay->isVisible() && !desktop->interactive());
        QSignalSpy changes(overlay, &QQuickItem::visibleChanged);
        updater.m_prepared = false;
        host.stop();
        QTRY_VERIFY(viewer.peerUpdate()->reconnecting());
        auto *countdown = window->findChild<QQuickItem *>("peerUpdateCountdown");
        QVERIFY(countdown && countdown->isVisible());
        QVERIFY(countdown->property("text").toString().contains("秒"));
        QCOMPARE(window->visibility(), QWindow::FullScreen);
        QVERIFY(overlay->isVisible() && !desktop->interactive());
        Session next(loop, 0);
        next.peerUpdate()->m_localVersion = rollback ? "0.0.1" : release->version;
        Updater replacement(next, &network);
        replacement.m_runtime = release->runtime;
        replacement.m_allowPeerUpdates = true;
        replacement.resumeAfterUpdate();
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QCOMPARE(window->visibility(), QWindow::FullScreen);
        QVERIFY(overlay->isVisible() && !desktop->interactive());
        QVERIFY(changes.isEmpty());
        QImage image(320, 180, QImage::Format_RGB32);
        image.fill(Qt::blue);
        next.sendFrame(codec::encode(image));
        QTRY_COMPARE(desktop->frameSize(), image.size());
        QTRY_VERIFY(!overlay->isVisible() && desktop->interactive() && desktop->hasActiveFocus());
        QCOMPARE(changes.count(), 1);
        QCOMPARE(window->visibility(), QWindow::FullScreen);
        viewer.clearNotice();
        QCOMPARE(window->findChild<QQuickItem *>("peerUpdateOffer")->isVisible(), rollback);
        QVERIFY(!window->findChild<QQuickItem *>("updatePeer")->isVisible());
        if (rollback)
            QCOMPARE(window->findChild<QQuickItem *>("peerUpdateOfferTitle")->property("text").toString(),
                     QString("更新未完成"));
        viewer.stop();
    }

    void localApprovalFlow()
    {
        // No host Bridge: this test can't capture the desktop or inject system input.
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &host);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        window->resize(window->minimumSize());
        QTest::qWait(100);
        settings(window, "advancedButton");
        click(window, "hostButton");
        QCOMPARE(host.state(), Session::Listening);
        preview(window, "invite.png");
        Session viewer(loop, host.listeningPort());
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        preview(window, "approve.png");
        click(window, "allowAudio");
        click(window, "allowView");
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!viewer.controlAllowed());
        QVERIFY(viewer.audioAllowed());
        host.stopAudio();
        QTRY_VERIFY(!viewer.audioAllowed());
        QVERIFY(!window->findChild<QQuickWindow *>("sharingStrip"));
        preview(window, "sharing.png");
        click(window, "hostFiles");
        QTRY_VERIFY(host.transfer()->inputBlocked());
        preview(window, "files.png");
        click(window, "closeFileTransfer");
        QTRY_VERIFY(!host.transfer()->inputBlocked());
        click(window, "stopSharing");
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QCOMPARE(host.state(), Session::Idle);
    }

    void mobileDeviceCards()
    {
        QQmlApplicationEngine engine;
        QQmlComponent component(&engine, QUrl("qrc:/qml/DeviceCard.qml"));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QVariantMap device{{"id", "mobile"}, {"name", "个人笔记本"}, {"online", true},
                           {"busy", false}, {"platform", "android"}, {"canHost", false},
                           {"deviceType", "phone"}, {"brand", "HONOR"}, {"model", "X50"},
                           {"system", "Android 14"}};
        QScopedPointer<QObject> card(component.createWithInitialProperties({
            {"device", device}, {"image", QImage{}}, {"listMode", true}, {"width", 640}, {"height", 58}
        }));
        QVERIFY2(card, qPrintable(component.errorString()));
        QCOMPARE(card->property("icon").toString(), "phone");
        QCOMPARE(card->property("summary").toString(), "手机 · HONOR · X50 · Android 14");
        auto *call = card->findChild<QQuickItem *>("accountCall_mobile");
        QVERIFY(call && !call->isVisible());
        device["deviceType"] = "tablet";
        QVERIFY(card->setProperty("device", device));
        QCOMPARE(card->property("icon").toString(), "tablet");
        QVERIFY(card->property("summary").toString().startsWith("平板"));
        QVERIFY(!call->isVisible());
        // Legacy desktop hubs omit capabilities and device metadata.
        QVERIFY(card->setProperty("device", QVariantMap{{"id", "mobile"}, {"name", "旧设备"},
                                                        {"online", true}, {"busy", false}}));
        QCOMPARE(card->property("icon").toString(), "devices");
        QVERIFY(call->isVisible());
    }

    void devicePagination()
    {
        QVERIFY(lan::initTls());
        QTemporaryDir tmp;
        Identity identity;
        QVERIFY(tmp.isValid() && identity.open(tmp.filePath("identity.pem")));
        RelayServer relay(QByteArray{});
        QVERIFY(relay.listen(QHostAddress::LocalHost, 0));
        PunchServer punch;
        Directory directory(relay, punch);
        directory.registrationOpen = true;
        QVERIFY(directory.setup(tmp.filePath("accounts.json"), identity.certificate, identity.key));
        QVERIFY(listenTestHub(directory, punch, QHostAddress::LocalHost));
        const auto server = QString("127.0.0.1:%1").arg(directory.serverPort());
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        const auto profile = tmp.filePath("viewer.dat");
        Session viewer(loop, 0, profile);
        auto *account = viewer.account();
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &viewer);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QTRY_VERIFY(window->isExposed());
        auto *grid = window->findChild<QQuickItem *>("accountList");
        auto *pager = window->findChild<QQuickItem *>("devicePager");
        QVERIFY(grid && pager);
        account->login(server, identity.pin(), "devices", "local-test-only", "笔记本", true);
        QTRY_COMPARE(account->devices().size(), 1);
        QVERIFY(deviceAction(window->contentItem(), "noOtherDevices"));
        QCOMPARE(grid->property("count").toInt(), 0);

        auto card = [&](const QString &id) { return deviceAction(grid, "deviceCard_" + id); };
        auto checkLayout = [&](int columns, int rows) {
            waitForLayout(window);
            QCOMPARE(grid->property("columns").toInt(), columns);
            QCOMPARE(grid->property("rows").toInt(), rows);
            QVERIFY(!card(account->id()));
            const auto entries = account->devices();
            const int count = entries.size() - 1;
            const int first = grid->property("first").toInt();
            QCOMPARE(pager->isVisible(), count > columns * rows);
            QList<QRectF> occupied;
            if (pager->isVisible()) occupied << pager->mapRectToItem(grid, pager->boundingRect());
            QRectF previous;
            for (int i = 0; i < count; ++i) {
                const auto row = entries[i].toMap();
                auto *item = card(row["id"].toString());
                QCOMPARE(bool(item), i >= first && i < first + columns * rows);
                if (!item) continue;
                const auto rect = item->mapRectToItem(grid, item->boundingRect());
                QVERIFY(grid->boundingRect().contains(rect));
                for (const auto &other : std::as_const(occupied)) QVERIFY(!other.intersects(rect));
                if (!previous.isEmpty()) {
                    if ((i - first) % columns) QVERIFY(rect.left() > previous.right() && rect.top() == previous.top());
                    else QVERIFY(rect.top() > previous.bottom());
                }
                previous = rect;
                occupied << rect;
                const auto id = row["id"].toString();
                QCOMPARE(bool(deviceAction(item, "accountCall_" + id)), row["online"].toBool() && !row["busy"].toBool());
                QVERIFY(deviceAction(item, "deviceDetails_" + id));
            }
        };
        std::vector<std::unique_ptr<Session>> peers;
        QStringList ids;
        const QStringList names{"笔记本", "实验室电脑", "办公室", "DESKTOP-1234567890ABCDEF", "台式机", "测试机", "工作站"};
        for (int i = 0; i < names.size(); ++i) {
            auto &peer = peers.emplace_back(std::make_unique<Session>(loop, 0, tmp.filePath(QString::number(i) + ".dat")));
            peer->account()->login(server, identity.pin(), "devices", "local-test-only", names[i], false);
            QTRY_VERIFY(peer->account()->online());
            QTRY_COMPARE(grid->property("count").toInt(), i + 1);
            ids << peer->account()->id();
            checkLayout(i < 2 || i == 3 ? 2 : 3, i < 3 ? 1 : 2);
            if (i == 2 || i == 3 || i == 5) preview(window, QString("devices-%1.png").arg(i + 1));
        }
        const auto pinned = account->devices().at(5).toMap()["id"].toString();
        selectAction(window, "deviceDetails_" + pinned);
        QTRY_VERIFY(window->findChild<QObject *>("deviceDialog")->property("opened").toBool());
        waitForLayout(window);
        const auto detail = [&](const QString &name) {
            const auto *field = window->findChild<QObject *>(name);
            return field ? field->property("value").toString() : QString{};
        };
        QCOMPARE(detail("deviceTypeDetail"), "电脑");
        QVERIFY(detail("deviceSystemDetail").startsWith("Windows"));
        QCOMPARE(detail("deviceNumberDetail").remove(' '), peers[ids.indexOf(pinned)]->account()->deviceNumber());
        click(window, "pinDevice");
        QTRY_COMPARE(account->devices().first().toMap()["id"].toString(), pinned);
        Profiles saved(profile);
        QVERIFY(saved.select(identity.pin(), "devices") && saved.devicePinned(pinned));
        QVERIFY(saved.select(identity.pin(), "different") && !saved.devicePinned(pinned));
        click(window, "closeDeviceDetails");
        peers[ids.indexOf(pinned)]->account()->logout();
        QTRY_COMPARE(account->devices().at(6).toMap()["id"].toString(), pinned);
        const auto offline = ids.first() == pinned ? ids.last() : ids.first();
        peers[ids.indexOf(offline)]->account()->logout();
        QTRY_COMPARE(account->devices().at(6).toMap()["id"].toString(), offline);
        QTRY_VERIFY(!account->devices().at(6).toMap()["online"].toBool());
        QCOMPARE(account->devices().at(5).toMap()["id"].toString(), pinned);
        const auto busy = account->devices().first().toMap()["id"].toString();
        peers[ids.indexOf(busy)]->host("127.0.0.1");
        QTRY_VERIFY(account->devices().at(4).toMap()["busy"].toBool());
        QCOMPARE(account->devices().at(4).toMap()["id"].toString(), busy);
        checkLayout(3, 2);
        preview(window, "devices-paged.png");
        window->resize(window->minimumSize());
        QTRY_COMPARE(window->size(), window->minimumSize());
        checkLayout(3, 2);
        preview(window, "devices-small.png");
        QVERIFY(!window->findChild<QQuickItem *>("previousDevicePage")->isEnabled());
        click(window, "nextDevicePage");
        QTRY_COMPARE(grid->property("currentPage").toInt(), 1);
        QVERIFY(!window->findChild<QQuickItem *>("nextDevicePage")->isEnabled());
        QTRY_VERIFY(card(offline) && card(offline)->isEnabled());
        checkLayout(3, 2);
        window->resize(1920, 1080);
        QTRY_COMPARE(grid->property("columns").toInt(), 4);
        checkLayout(4, 2);
        window->resize(1060, 580);
        QTRY_COMPARE(grid->property("currentPage").toInt(), 1);
        const auto point = grid->mapToScene(grid->boundingRect().center());
        QWheelEvent wheel(point, window->mapToGlobal(point), {}, {0, 120}, {}, {}, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window, &wheel);
        QTRY_COMPARE(grid->property("currentPage").toInt(), 0);
        selectAction(window, "devicePage_1");
        QTRY_COMPARE(grid->property("currentPage").toInt(), 1);
        click(window, "previousDevicePage");
        QTRY_COMPARE(grid->property("currentPage").toInt(), 0);
        click(window, "deviceViewToggle");
        QTRY_VERIFY(grid->property("listMode").toBool());
        QTRY_VERIFY(card(offline) && card(offline)->isEnabled());
        checkLayout(1, 7);
        preview(window, "devices-list.png");
        click(window, "deviceViewToggle");
        click(window, "nextDevicePage");
        QTRY_COMPARE(grid->property("currentPage").toInt(), 1);
        account->remove(offline);
        QTRY_COMPARE(grid->property("count").toInt(), 6);
        QCOMPARE(grid->property("currentPage").toInt(), 0);
        QVERIFY(!pager->isVisible());
        window->resize(1920, 1080);
        for (int i = 0; i < 6; ++i) {
            auto &peer = peers.emplace_back(std::make_unique<Session>(loop, 0, tmp.filePath(QString("large%1.dat").arg(i))));
            peer->account()->login(server, identity.pin(), "devices", "local-test-only", QString("工作站 %1").arg(i), false);
            QTRY_COMPARE(grid->property("count").toInt(), 7 + i);
        }
        checkLayout(4, 3);
        preview(window, "devices-large.png");
    }

    void accountApprovalFlow()
    {
        // Real hub and TLS on loopback, private test profiles. Neither endpoint
        // has a Bridge, so there is no desktop capture or native input injection.
        QVERIFY(lan::initTls());
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        Identity identity;
        QVERIFY(identity.open(tmp.filePath("identity.pem")));
        RelayServer relay(QByteArray{});
        QVERIFY(relay.listen(QHostAddress::LocalHost, 0));
        PunchServer punch;
        Directory directory(relay, punch);
        directory.registrationOpen = true;
        QVERIFY(directory.setup(tmp.filePath("accounts.json"), identity.certificate, identity.key));
        QVERIFY(listenTestHub(directory, punch, QHostAddress::LocalHost));
        const auto server = QString("127.0.0.1:%1").arg(directory.serverPort());
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0, tmp.filePath("host.dat"));
        Session viewer(loop, 0, tmp.filePath("viewer.dat"));
        // Supply two independent wallpaper files without collecting the user's
        // desktop in a screenshot or the documentation packaged with the client.
        auto source = [&](const QString &sample, const QColor &color) {
            const auto stock = qEnvironmentVariable("WINDIR") + "/Web/Wallpaper/" + sample;
            if (qEnvironmentVariableIsSet("SR_SCREENSHOTS") && QFileInfo::exists(stock)) return stock;
            QImage image(640, 360, QImage::Format_RGB32);
            image.fill(color);
            const auto path = tmp.filePath(color.name().mid(1) + ".png");
            image.save(path);
            return path;
        };
        host.account()->wallpapers()->configure([file = source("Windows/img0.jpg", Qt::blue)] { return file; });
        viewer.account()->wallpapers()->configure([file = source("ThemeC/img29.jpg", Qt::green)] { return file; });
        QQmlApplicationEngine hostEngine, viewerEngine;
        auto setup = [](QQmlApplicationEngine &engine, Session &session) {
            engine.rootContext()->setContextProperty("session", &session);
            engine.load(QUrl("qrc:/qml/Main.qml"));
            return qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        };
        auto *local = setup(hostEngine, host);
        auto *remote = setup(viewerEngine, viewer);
        QVERIFY(local && remote);
        local->resize(local->minimumSize());
        QTRY_VERIFY(local->isExposed() && remote->isExposed());
        auto signIn = [&](QQuickWindow *window, Session &session, const QString &name, bool create) {
            click(window, "accountMode");
            accountMenu(window, "accountLogin");
            auto fill = [window](const char *field, const QString &value) {
                auto *item = window->findChild<QQuickItem *>(field);
                return item && item->isVisible() && item->setProperty("text", value);
            };
            QVERIFY(fill("accountName", name));
            QVERIFY(window->findChild<QQuickItem *>("rememberLogin")->property("checked").toBool());
            QVERIFY(!window->findChild<QQuickItem *>("accountServer")->isVisible());
            if (create) preview(window, "account-login.png");
            click(window, "serverShortcut");
            QCOMPARE(window->findChild<QQuickItem *>("accountServer")->property("text").toString(),
                     session.account()->defaultServer());
            if (create) preview(window, "server.png");
            QVERIFY(fill("accountServer", server));
            if (create) {
                QVERIFY(fill("accountPin", "1234"));
                click(window, "saveServer");
                QVERIFY(!session.account()->busy() && !session.account()->error().isEmpty());
                QCOMPARE(window->findChild<QQuickItem *>("accountServer")->property("text").toString(), server);
            }
            QVERIFY(fill("accountPin", identity.pin()));
            click(window, "saveServer");
            session.clearNotice();
            if (create) click(window, "accountToggle");
            QVERIFY(fill("accountUser", "campus-lab"));
            QVERIFY(fill("accountPassword", "local-test-only"));
            click(window, "accountSubmit");
            QVERIFY(window->findChild<QQuickItem *>("accountPassword")->property("text").toString().isEmpty());
            QTRY_VERIFY_WITH_TIMEOUT(session.account()->online(), 15000);
        };
        directory.loginLifetimeMs = 80;
        signIn(local, host, "实验室电脑", true);
        QVERIFY(host.account()->online());
        host.account()->disconnectForRestart();
        QTest::qWait(120);
        directory.loginLifetimeMs = 7 * Directory::DayMs;
        host.account()->autoLogin();
        QTRY_VERIFY(local->findChild<QQuickItem *>("accountPassword")->isVisible());
        QVERIFY(!host.account()->canResume() && !host.account()->online());
        auto *password = local->findChild<QQuickItem *>("accountPassword");
        QVERIFY(password->property("text").toString().isEmpty());
        QCOMPARE(local->findChild<QQuickItem *>("accountUser")->property("text").toString(), "campus-lab");
        preview(local, "account-expired.png");
        click(local, "rememberLogin");
        QVERIFY(password->setProperty("text", "local-test-only"));
        click(local, "accountSubmit");
        QTRY_VERIFY(host.account()->online());
        QVERIFY(!Profiles(tmp.filePath("host.dat")).settings().contains("loginTicket"));
        signIn(remote, viewer, "个人笔记本", false);
        QVERIFY(viewer.account()->online());
        const auto rememberedId = viewer.account()->id();
        QTRY_COMPARE(host.account()->devices().size(), 2);
        viewer.account()->disconnectForRestart();
        QTRY_VERIFY(!host.account()->devices().first().toMap()["online"].toBool());
        viewer.account()->autoLogin();
        QTRY_COMPARE(viewer.account()->id(), rememberedId);
        QVERIFY(!remote->findChild<QQuickItem *>("accountPassword")->isVisible());
        const auto call = "accountCall_" + host.account()->id();
        const auto remove = "accountRemove_" + viewer.account()->id();
        QTRY_VERIFY(deviceAction(remote->contentItem(), call));
        QTRY_COMPARE(viewer.account()->wallpapers()->images().size(), 2);
        QTRY_COMPARE(host.account()->wallpapers()->images().size(), 2);
        const auto coverName = "wallpaper_" + host.account()->id();
        const auto visibleCover = [&] {
            auto *cover = deviceAction(remote->contentItem(), coverName);
            return cover && !cover->property("image").value<QImage>().isNull();
        };
        QTRY_VERIFY(visibleCover());
        QPointer<QQuickItem> photo = deviceAction(remote->contentItem(), coverName);
        click(remote, "deviceViewToggle");
        QTRY_VERIFY(!photo || photo->property("image").value<QImage>().isNull());
        click(remote, "deviceViewToggle");
        QTRY_VERIFY(visibleCover());
        photo = deviceAction(remote->contentItem(), coverName);
        remote->setProperty("trayAvailable", true);
        QVERIFY(QMetaObject::invokeMethod(remote, "hideToTray"));
        QTRY_VERIFY(!photo || photo->property("image").value<QImage>().isNull());
        QVERIFY(QMetaObject::invokeMethod(remote, "showFromTray"));
        QTRY_VERIFY(visibleCover());
        const auto ownNumber = viewer.account()->deviceNumber();
        QVERIFY(!deviceAction(remote->contentItem(), "deviceDetails_" + viewer.account()->id()));
        auto changeName = [&](const QString &id, const QString &name) {
            if (id == viewer.account()->id()) accountMenu(remote, "accountSelf");
            else selectAction(remote, "deviceDetails_" + id);
            QTRY_VERIFY(remote->findChild<QObject *>("deviceDialog")->property("opened").toBool());
            waitForLayout(remote);
            auto *edit = remote->findChild<QQuickItem *>("deviceNameEditor");
            QVERIFY(edit && edit->isVisible() && edit->setProperty("text", name));
            if (id == host.account()->id()) preview(remote, "device-details.png");
            click(remote, "saveDeviceName");
            QTRY_VERIFY(!remote->findChild<QObject *>("deviceDialog"));
            viewer.clearNotice();
        };
        changeName(host.account()->id(), "工位电脑");
        QTRY_COMPARE(host.account()->name(), "工位电脑");
        changeName(viewer.account()->id(), "笔记本");
        QTRY_COMPARE(viewer.account()->name(), "笔记本");
        QCOMPARE(viewer.account()->deviceNumber(), ownNumber);
        preview(remote, "account-devices.png");
        click(remote, "accountButton");
        waitForLayout(remote);
        preview(remote, "account-menu.png");
        QTest::keyClick(remote, Qt::Key_Escape);
        click(remote, "helpButton");
        waitForLayout(remote);
        preview(remote, "device-help.png");
        selectAction(remote, "helpQuestion1");
        QTest::keyClick(remote, Qt::Key_Escape);
        settings(remote, "shareWallpaper");
        QTRY_VERIFY(!host.account()->wallpapers()->images().contains(viewer.account()->id()));
        click(remote, "shareWallpaper");
        QTest::keyClick(remote, Qt::Key_Escape);
        QTRY_COMPARE(host.account()->wallpapers()->images().size(), 2);
        local->setProperty("trayAvailable", true);
        QVERIFY(QMetaObject::invokeMethod(local, "hideToTray"));
        QTRY_VERIFY(!local->isVisible());
        selectAction(remote, call);
        QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Viewing, 15000);
        QTRY_VERIFY(local->isVisible());
        QVERIFY(host.autoGranted() && !host.trustedPeer());
        QVERIFY(viewer.controlAllowed() && !viewer.audioAllowed());
        QVERIFY(local->findChild<QQuickItem *>("revokePeer")->isVisible());
        QVERIFY(local->findChild<QQuickItem *>("authorizationHint")->property("text").toString().contains("同账号"));
        preview(local, "account-auto-control.png");
        click(remote, "disconnect");
        QTRY_COMPARE(host.state(), Session::Idle);
        host.clearNotice();
        settings(local, "securityButton");
        QTRY_VERIFY(local->findChild<QObject *>("preferences")->property("opened").toBool());
        waitForLayout(local);
        auto *automatic = local->findChild<QQuickItem *>("allowSameAccountControl");
        QVERIFY(automatic && automatic->isVisible() && automatic->property("checked").toBool());
        auto *scope = local->findChild<QQuickItem *>("sameAccountScope");
        auto *warning = local->findChild<QQuickItem *>("mobileAdminWarning");
        QVERIFY(scope && scope->isVisible() && scope->property("text").toString().contains("Android"));
        QVERIFY(scope->property("text").toString().contains("管理员模式"));
        QVERIFY(warning && warning->isVisible() && warning->property("text").toString().contains("自行上报"));
        QVERIFY(warning->property("text").toString().contains("单独信任"));
        preview(local, "account-security.png");
        click(local, "allowSameAccountControl");
        QVERIFY(!host.account()->allowSameAccountControl());
        QVERIFY(viewer.account()->allowSameAccountControl());
        click(local, "closePreferences");
        selectAction(remote, call);
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 15000);
        auto *trust = local->findChild<QQuickItem *>("trustControl");
        QVERIFY(trust && trust->isVisible() && !trust->property("checked").toBool());
        preview(local, "account-request.png");
        click(local, "trustControl");
        click(local, "allowAudio");
        QVERIFY(!local->findChild<QQuickItem *>("allowView")->isEnabled());
        click(local, "allowControl");
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(viewer.controlAllowed() && viewer.audioAllowed());
        click(remote, "disconnect");
        QTRY_COMPARE(host.state(), Session::Idle);
        host.clearNotice();
        accountMenu(local, "trustedTab");
        QTRY_VERIFY(deviceAction(local->contentItem(), "accountRevoke_" + viewer.account()->id()));
        preview(local, "account-trusted.png");
        click(local, "allDevicesTab");

        selectAction(remote, call);
        QTRY_COMPARE_WITH_TIMEOUT(viewer.state(), Session::Viewing, 15000);
        QVERIFY(viewer.controlAllowed() && !viewer.audioAllowed());
        preview(local, "account-sharing.png");
        click(local, "revokePeer");
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QCOMPARE(host.state(), Session::Idle);
        selectAction(remote, call);
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), Session::Authorizing, 15000);
        QVERIFY(!trust->property("checked").toBool());
        click(local, "refuse");
        QTRY_COMPARE(viewer.state(), Session::Idle);
        const auto detail = "deviceDetails_" + viewer.account()->id();
        accountMenu(remote, "accountLogout");
        QTRY_VERIFY(!host.account()->devices().first().toMap()["online"].toBool());
        selectAction(local, detail);
        QTRY_VERIFY(deviceAction(local->contentItem(), remove));
        host.clearNotice();
        preview(local, "account-offline.png");
        selectAction(local, remove);
        selectAction(local, remove);
        QTRY_VERIFY(!deviceAction(local->contentItem(), detail));
        QCOMPARE(host.account()->devices().size(), 1);
        QTRY_VERIFY(deviceAction(local->contentItem(), "noOtherDevices"));
        accountMenu(local, "accountLogout");
        QVERIFY(!host.account()->online());
    }

    void assistanceAndAdminApproval()
    {
        QVERIFY(lan::initTls());
        QTemporaryDir tmp;
        Identity identity;
        QVERIFY(tmp.isValid() && identity.open(tmp.filePath("identity.pem")));
        RelayServer relay(QByteArray{});
        PunchServer punch;
        Directory directory(relay, punch);
        directory.registrationOpen = true;
        QVERIFY(relay.listen(QHostAddress::LocalHost, 0));
        QVERIFY(directory.setup(tmp.filePath("accounts.json"), identity.certificate, identity.key));
        QVERIFY(listenTestHub(directory, punch, QHostAddress::LocalHost));
        const auto server = QString("127.0.0.1:%1").arg(directory.serverPort());
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0, tmp.filePath("host.dat")), viewer(loop, 0, tmp.filePath("partner.dat"));
        host.setElevated(true);
        host.account()->login(server, identity.pin(), "campus-lab", "local-test-only", "实验室电脑", true);
        viewer.account()->login(server, identity.pin(), "partner", "local-test-only", "个人笔记本", true);
        QTRY_VERIFY(host.account()->online() && viewer.account()->online());
        QQmlApplicationEngine a, b;
        a.rootContext()->setContextProperty("session", &host);
        b.rootContext()->setContextProperty("session", &viewer);
        a.load(QUrl("qrc:/qml/Main.qml"));
        b.load(QUrl("qrc:/qml/Main.qml"));
        auto *local = qobject_cast<QQuickWindow *>(a.rootObjects().value(0));
        auto *remote = qobject_cast<QQuickWindow *>(b.rootObjects().value(0));
        QVERIFY(local && remote);
        QTRY_VERIFY(local->isExposed() && remote->isExposed());
        click(local, "assistMode");
        click(remote, "assistMode");
        click(local, "assistToggle");
        QTRY_COMPARE(host.account()->verificationCode().size(), 6);
        auto *digits = local->findChild<QQuickItem *>("assistCode");
        QCOMPARE(digits->property("text").toString(), "••••••");
        preview(local, "assistance.png");
        auto old = host.account()->verificationCode();
        click(local, "showAssistCode");
        QCOMPARE(digits->property("text").toString(), old);
        click(local, "refreshAssistCode");
        QTRY_COMPARE(host.account()->verificationCode().size(), 6);
        QVERIFY(host.account()->verificationCode() != old);
        QCOMPARE(digits->property("text").toString(), "••••••");
        const auto grouped = local->findChild<QQuickItem *>("deviceNumber")->property("text").toString();
        QCOMPARE(grouped.size(), 11);
        if (QGuiApplication::platformName() == "offscreen") {
            click(local, "copyAssist");
            const auto invitation = QGuiApplication::clipboard()->text();
            QVERIFY(invitation.contains(grouped) && invitation.contains(host.account()->verificationCode()));
            QGuiApplication::clipboard()->clear();
            host.clearNotice();
        }
        local->resize(local->minimumSize());
        preview(local, "assist-minimum.png");
        QVERIFY(remote->findChild<QQuickItem *>("partnerId")->setProperty("text", grouped));
        QVERIFY(!remote->findChild<QQuickItem *>("submitAssist")->isEnabled());
        preview(remote, "verification.png");
        auto *code = remote->findChild<QQuickItem *>("partnerCode");
        QVERIFY(code && code->isVisible() && code->isEnabled());
        QVERIFY(code->setProperty("text", host.account()->verificationCode()));
        click(remote, "submitAssist");
        QTRY_VERIFY(code->property("text").toString().isEmpty());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QVERIFY(!local->findChild<QQuickItem *>("trustControl")->isVisible());
        preview(local, "assist-request.png");
        click(local, "allowView");
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!viewer.controlAllowed());
        click(remote, "disconnect");
        QTRY_COMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(host.account()->verificationCode().size(), 6);
        click(local, "assistToggle");
        QVERIFY(!host.account()->assistanceEnabled());
        viewer.account()->logout();
        viewer.account()->login(server, identity.pin(), "campus-lab", "local-test-only", "个人笔记本", false);
        QTRY_COMPARE(viewer.account()->devices().size(), 2);
        viewer.account()->call(host.account()->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        auto *trust = local->findChild<QQuickItem *>("trustControl");
        QVERIFY(trust->isVisible() && trust->property("text").toString().contains("管理员"));
        click(local, "trustControl");
        preview(local, "admin-trust.png");
        click(local, "allowControl");
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(host.trustedPeer());
        click(local, "revokePeer");
        QTRY_COMPARE(viewer.state(), Session::Idle);
        QVERIFY(host.account()->trustedDevices().isEmpty());
    }

    void controllerFlow()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.host("127.0.0.1");
        QSignalSpy input(&host, &Session::inputReceived);
        QSignalSpy released(&host, &Session::releaseRequested);
        Session viewer(loop, host.listeningPort());
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &viewer);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        auto *view = window->findChild<DesktopView *>("desktopView");
        QVERIFY(view);
        viewer.configureVideo(1080, 60, 12, 1, false);
        // An offscreen viewer has a synthetic screen. Its connection flow
        // must not depend on whether the physical Windows console is locked.
        // Native desktop boundary behavior is covered by lockscreen_tests.
        std::unique_ptr<Bridge> bridge;
        if (QGuiApplication::platformName() == "offscreen") {
            bridge = std::make_unique<Bridge>(viewer, *view, *window,
                [](QString &, bool, bool) { return QImage(); }, [](const Input &) { return false; });
        } else {
            bridge = std::make_unique<Bridge>(viewer, *view, *window);
        }
        viewer.setProperty("followDisplay", true);
        QSignalSpy requested(&host, &Session::desktopModeRequested);
        QTest::qWait(100);
        settings(window, "advancedButton");
        window->findChild<QObject *>("remoteIp")->setProperty("text", "127.0.0.1");
        window->findChild<QObject *>("codeInput")->setProperty("text", host.code());
        click(window, "joinButton");
        QTRY_COMPARE(host.state(), Session::Authorizing);
        preview(window, "waiting.png");
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QImage frame(1024, 576, QImage::Format_RGB32);
        frame.fill(QColor("#4477cc"));
        host.sendFrame(codec::encode(frame));
        QTRY_COMPARE(view->frameSize(), frame.size());
        QTRY_COMPARE(requested.size(), 1);
        QCOMPARE(requested.first().first().toSize(), window->screen()->size() * window->screen()->devicePixelRatio());
        QVERIFY(host.videoSettings().displayLimit.isEmpty());
        QTRY_VERIFY(host.canSendFrame());
        window->setProperty("trayAvailable", true);
        QVERIFY(QMetaObject::invokeMethod(window, "hideToTray"));
        QTRY_VERIFY(!window->isExposed());
        // The last frame arrives while hidden. No later refresh can hide a
        // stale texture, broken decoder reference or failed redraw.
        const auto idr = QByteArray::fromBase64(
            "AAAAAWdkAAyssgQI2AiAAAADAIAAADxHihUkAAAAAWjrw8siwAAAAWWIhAS//ujJ"
            "/MsrL+PUN7NGKbNJpxzCPR0w6vUco/HkPppnUBn43/tc7vePAAHUAaUkWi+B");
        host.sendFrame(idr);
        QTRY_COMPARE(view->frameSize(), QSize(128, 128));
        QTRY_VERIFY(host.canSendFrame());
        QVERIFY(QMetaObject::invokeMethod(window, "showFromTray"));
        QTRY_VERIFY(window->isExposed());
        waitForLayout(window);
        const auto rendered = window->grabWindow();
        QVERIFY(!rendered.isNull());
        const auto color = rendered.pixelColor(rendered.width() / 2, rendered.height() / 2);
        QVERIFY(color.red() > 220 && color.blue() < 50);
        host.sendFrame(codec::encode(frame));
        QTRY_COMPARE(view->frameSize(), frame.size());
        QVERIFY(view->interactive());
        preview(window, "viewer.png");
        click(window, "viewerFiles");
        QTRY_VERIFY(viewer.transfer()->inputBlocked());
        QVERIFY(!view->interactive());
        click(window, "closeFileTransfer");
        QTRY_VERIFY(view->interactive());
        released.clear();
        input.clear();
        const auto actions = [&input] { return nonMoveInputs(input); };
        const auto center = view->mapToScene(view->boundingRect().center()).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, {}, center);
        QTRY_COMPARE(actions().size(), 2);
        QCOMPARE(actions().first().action, Input::Down);
        QCOMPARE(actions().first().code, 1);
        QCOMPARE(actions().last().action, Input::Up);
        QCOMPARE(actions().last().code, 1);
        input.clear();
        QKeyEvent press(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, 30, 65, 0, "a");
        QCoreApplication::sendEvent(view, &press);
        QTRY_COMPARE(actions().size(), 1);
        QCOMPARE(actions().first().action, Input::KeyDown);
        QCOMPARE(actions().first().code, 65);
        view->setInteractive(false);
        QTRY_VERIFY(!released.isEmpty());
        click(window, "disconnect");
        QTRY_COMPARE(host.state(), Session::Idle);
        QVERIFY(view->frameSize().isEmpty());
    }

    void fullscreenControls()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        const bool statsBefore = viewer.showStreamStats();
        const auto restore = qScopeGuard([&] { viewer.setShowStreamStats(statsBefore); });
        viewer.setShowStreamStats(true);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &viewer);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        auto *view = window->findChild<DesktopView *>("desktopView");
        auto *bar = window->findChild<QQuickItem *>("viewerBar");
        auto *handle = window->findChild<QQuickItem *>("controlHandle");
        auto *menu = window->findChild<QObject *>("fullscreenMenu");
        auto *stats = window->findChild<QQuickItem *>("streamStats");
        auto *metrics = window->findChild<QQuickItem *>("streamStatsText");
        QVERIFY(view && bar && handle && menu && stats && metrics);
        QSignalSpy requested(&host, &Session::desktopModeRequested);
        Bridge bridge(viewer, *view, *window, [](QString &, bool, bool) { return QImage(); },
                      [](const Input &) { return true; });
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(viewer.canSwitchDisplay());
        host.reportDesktopMode({}, {1920, 1080}, true);
        QTRY_COMPARE(viewer.desktopPixels(), QSize(1920, 1080));
        QImage image(1024, 576, QImage::Format_RGB32);
        image.fill(QColor("#4477cc"));
        host.sendFrame(codec::encode(image));
        QTRY_COMPARE(view->frameSize(), image.size());
        QVERIFY(bar->isVisible() && !stats->isVisible() && !handle->isVisible());
        QVERIFY(!view->wantsKeyboard());
        QVERIFY(host.videoSettings().displayLimit.isEmpty());
        auto *displayMenu = window->findChild<QObject *>("displayMenu");
        QVERIFY(displayMenu);
        click(window, "viewerResolution");
        QTRY_VERIFY(displayMenu->property("opened").toBool() && !view->interactive());
        preview(window, "display-mode.png");
        click(window, "followLocal");
        QTRY_VERIFY(view->interactive());
        const auto screen = window->screen();
        const auto pixels = screen->size() * screen->devicePixelRatio();
        QTRY_COMPARE(requested.size(), 1);
        QCOMPARE(requested.first().first().toSize(), pixels);
        QVERIFY(host.videoSettings().displayLimit.isEmpty());
        click(window, "toggleFullscreen");
        QTRY_COMPARE(window->visibility(), QWindow::FullScreen);
        QTRY_VERIFY(view->wantsKeyboard());
        QTRY_VERIFY(handle->isVisible() && stats->isVisible());
        QVERIFY(!bar->isVisible());
        QCOMPARE(view->mapToScene(QPointF()), QPointF());
        QCOMPARE(view->imageRect().size(), QSizeF(image.size()).scaled(view->size(), Qt::KeepAspectRatio));
        const auto text = metrics->property("text").toString();
        QVERIFY(text.contains("1024 × 576") && text.contains("fps")
                && text.contains("ms") && text.contains("Mbps"));
        QCOMPARE(stats->x() + stats->width(), window->width() - 16);
        QCOMPARE(text.split('\n').size(), 4);
        QVERIFY(stats->width() < 155);
        QCOMPARE(QQmlProperty(stats, "border.width").read().toInt(), 0);
        QCOMPARE(metrics->property("style").toInt(), 0); // Text.Normal
        QVERIFY(!stats->isEnabled());
        QVERIFY(stats->property("color").value<QColor>().alpha() < 0x99);
        QVERIFY(stats->y() + stats->height() <= window->height() - 84);
        preview(window, "fullscreen.png");

        // Once the host has really switched, a matching frame fills the screen.
        host.reportDesktopMode(pixels, pixels, true);
        QTRY_COMPARE(viewer.desktopPixels(), pixels);
        QImage matching(window->size(), QImage::Format_RGB32);
        // Synthetic remote desktop with a light taskbar. Exercise the same
        // frame path and pointer mapping without reading the user's desktop.
        const QRect taskbar(0, matching.height() - 48, matching.width(), 48);
        {
            QPainter painter(&matching);
            QLinearGradient backdrop(0, 0, matching.width(), matching.height());
            backdrop.setColorAt(0, QColor("#193870"));
            backdrop.setColorAt(0.62, QColor("#4274d6"));
            backdrop.setColorAt(1, QColor("#aecffd"));
            painter.fillRect(matching.rect(), backdrop);
            painter.fillRect(taskbar, QColor("#f0f5fc"));
            painter.setPen(QColor("#142647"));
            painter.setFont(QFont("Segoe UI", 10));
            painter.drawText(taskbar.adjusted(18, 0, -18, 0), Qt::AlignVCenter | Qt::AlignRight, "10:25\n2026/12/25");
        }
        QTRY_VERIFY(host.canSendFrame());
        host.sendFrame(codec::encode(matching));
        QTRY_COMPARE(view->frameSize(), matching.size());
        QTRY_COMPARE(view->imageRect(), QRectF(QPointF(), window->size()));
        QVERIFY(!taskbar.intersects(stats->mapRectToScene(stats->boundingRect()).toAlignedRect()));
        viewer.clearNotice();
        if (qEnvironmentVariableIsSet("SR_SCREENSHOTS")) {
            // Let the real rate counters sample a complete interval.
            const auto packet = codec::encode(matching);
            for (int frame = 0; frame < 70; ++frame) {
                if (host.canSendFrame()) host.sendFrame(packet);
                QTest::qWait(20);
            }
        }
        // Overlay metrics must never steal clicks from the underlying desktop.
        QSignalSpy inputs(&host, &Session::inputReceived);
        const auto pos = stats->mapToScene(stats->boundingRect().center()).toPoint();
        const auto clock = QPoint(taskbar.right() - 48, taskbar.center().y());
        for (const auto point : {pos, clock}) {
            const auto desktopPoint = view->toDesktop(point);
            QVERIFY(desktopPoint.has_value());
            QTest::mouseClick(window, Qt::LeftButton, {}, point);
            QTRY_COMPARE(nonMoveInputs(inputs).size(), 2);
            const auto buttons = nonMoveInputs(inputs);
            QCOMPARE(buttons.first().action, Input::Down);
            QCOMPARE(buttons.last().action, Input::Up);
            for (const auto &button : buttons) {
                QCOMPARE(button.code, 1);
                QCOMPARE(QPoint(button.x, button.y), *desktopPoint);
            }
            inputs.clear();
        }
        click(window, "controlHandle");
        QTRY_VERIFY(menu->property("opened").toBool() && !view->interactive());
        QVERIFY(!view->wantsKeyboard());
        preview(window, "fullscreen-menu.png");
        click(window, "viewerResolution");
        QTRY_VERIFY(displayMenu->property("opened").toBool() && !view->interactive());
        click(window, "liveStreamStats");
        QTRY_VERIFY(!stats->isVisible() && !viewer.showStreamStats());
        click(window, "liveStreamStats");
        QTRY_VERIFY(stats->isVisible() && viewer.showStreamStats());
        click(window, "followHost");
        QTRY_VERIFY(view->interactive());
        QTRY_COMPARE(requested.size(), 2);
        QVERIFY(requested.last().first().toSize().isEmpty());
        host.reportDesktopMode({}, {1920, 1080}, true);
        QTRY_VERIFY(host.canSendFrame());
        host.sendFrame(codec::encode(image));
        QTRY_COMPARE(view->frameSize(), image.size());
        QVERIFY(view->imageRect().size() == QSizeF(image.size()).scaled(view->size(), Qt::KeepAspectRatio));
        click(window, "controlHandle");
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!menu->property("visible").toBool() && view->interactive());
        const auto start = handle->mapToScene(handle->boundingRect().center()).toPoint();
        QTest::mousePress(window, Qt::LeftButton, {}, start);
        QTest::mouseMove(window, start + QPoint(32, 24));
        QTest::mouseMove(window, start + QPoint(100, 80));
        QTest::mouseRelease(window, Qt::LeftButton, {}, start + QPoint(100, 80));
        QTRY_VERIFY(handle->y() > 40);
        QVERIFY(!menu->property("visible").toBool());
        click(window, "controlHandle");
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::mouseClick(window, Qt::LeftButton, {}, QPoint(30, 30));
        QTRY_VERIFY(!menu->property("visible").toBool() && view->interactive());
        click(window, "controlHandle");
        click(window, "pauseControl");
        QTRY_VERIFY(!menu->property("visible").toBool() && !view->interactive());
        QVERIFY(!view->wantsKeyboard());
        click(window, "controlHandle");
        click(window, "pauseControl");
        QTRY_VERIFY(view->wantsKeyboard());
        click(window, "controlHandle");
        click(window, "viewerFiles");
        QTRY_VERIFY(viewer.transfer()->inputBlocked() && !menu->property("visible").toBool());
        click(window, "closeFileTransfer");
        QTRY_VERIFY(view->interactive());
        click(window, "controlHandle");
        click(window, "toggleFullscreen");
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
        QTRY_VERIFY(bar->isVisible() && !handle->isVisible() && !stats->isVisible());
        QVERIFY(view->y() > 0);
        QVERIFY(!view->wantsKeyboard());
        // Exercise the local Ctrl+Alt+Home path without sending OS input.
        click(window, "toggleFullscreen");
        QTRY_VERIFY(view->wantsKeyboard());
        emit view->leaveFullScreenRequested();
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
        QVERIFY(!view->wantsKeyboard());
        click(window, "toggleFullscreen");
        click(window, "controlHandle");
        click(window, "disconnect");
        QTRY_COMPARE(host.state(), Session::Idle);
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
        QVERIFY(!view->wantsKeyboard());
        QVERIFY(!menu->property("visible").toBool());
        for (const auto &signal : inputs)
            QCOMPARE(signal.first().value<Input>().action, Input::Move);
    }

    void remoteControlsHostWindow()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &host);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        auto *view = window->findChild<DesktopView *>("desktopView");
        auto *button = window->findChild<QQuickItem *>("sessionHelp");
        auto *help = window->findChild<QObject *>("help");
        QVERIFY(view && button && help);
        QTRY_VERIFY(window->isExposed());

        // Treat the host client area as the entire desktop. Only Qt receives
        // the mouse events; neither screen capture nor Win32 input is used.
        QPoint cursor;
        int injected = 0;
        Bridge bridge(host, *view, *window, [](QString &, bool, bool) { return QImage(); },
            [&](const Input &in) {
                ++injected;
                if (in.action == Input::Move) {
                    cursor = QPoint(qRound(in.x * (window->width() - 1) / 65535.0),
                                    qRound(in.y * (window->height() - 1) / 65535.0));
                    QTest::mouseMove(window, cursor);
                } else if (in.action == Input::Down) {
                    QTest::mousePress(window, Qt::LeftButton, {}, cursor);
                } else if (in.action == Input::Up) {
                    QTest::mouseRelease(window, Qt::LeftButton, {}, cursor);
                }
                return true;
            });
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        click(window, "allowControl");
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        QVERIFY(!window->findChild<QQuickWindow *>("sharingStrip"));
        QVERIFY(window->title().contains("远程控制中"));
        const auto send = [&](Input::Action action, QPoint p) {
            viewer.sendInput({action, quint8(action != Input::Move),
                quint16(qRound(p.x() * 65535.0 / (window->width() - 1))),
                quint16(qRound(p.y() * 65535.0 / (window->height() - 1)))});
        };
        const auto center = button->mapToScene(button->boundingRect().center()).toPoint();
        const auto outside = center + QPoint(0, 90);
        send(Input::Down, center);
        QTRY_VERIFY(button->property("pressed").toBool());
        send(Input::Move, outside);
        QTRY_COMPARE(cursor, outside);
        QTRY_VERIFY(!button->property("pressed").toBool());
        send(Input::Up, outside);
        QTRY_COMPARE(injected, 5); // Down and Up each include a positioning move.
        QVERIFY(!help->property("visible").toBool());

        const auto remoteClick = [&](const char *name) {
            auto *item = window->findChild<QQuickItem *>(name);
            QVERIFY(item && item->isVisible());
            const auto point = item->mapToScene(item->boundingRect().center()).toPoint();
            send(Input::Down, point);
            send(Input::Up, point);
        };
        remoteClick("hostFiles");
        QTRY_VERIFY(host.transfer()->inputBlocked());
        preview(window, "files-host.png");
        send(Input::Move, outside);
        QTRY_COMPARE(cursor, outside);
        const int before = injected;
        viewer.sendInput({Input::KeyDown, VK_RETURN});
        viewer.sendInput({Input::KeyUp, VK_RETURN});
        remoteClick("closeFileTransfer");
        QTRY_VERIFY(!host.transfer()->inputBlocked());
        QCOMPARE(injected, before);
        remoteClick("hostFiles");
        QTRY_VERIFY(host.transfer()->inputBlocked());
        QSignalSpy picker(host.transfer(), &FileTransfer::pickerOpened);
        remoteClick("offerFile");
        QTRY_VERIFY(!host.transfer()->inputBlocked());
        QCOMPARE(picker.size(), 0);
        QVERIFY(!host.transfer()->busy());
        QTemporaryFile sample;
        QVERIFY(sample.open());
        sample.write("transfer");
        sample.close();
        QVERIFY(viewer.transfer()->offer(QUrl::fromLocalFile(sample.fileName())));
        QTRY_VERIFY(host.transfer()->pending());
        remoteClick("reviewFile");
        QTRY_VERIFY(host.transfer()->inputBlocked());
        remoteClick("acceptFile");
        QTRY_VERIFY(!host.transfer()->inputBlocked());
        QCOMPARE(picker.size(), 0);
        QVERIFY(host.transfer()->pending());
        host.transfer()->cancel();
        QTRY_VERIFY(!viewer.transfer()->busy());
        click(window, "hostFiles");
        QTRY_VERIFY(host.transfer()->inputBlocked());
        host.transfer()->setPickerOpen(true);
        const int beforePicker = injected;
        QSignalSpy barrier(&host, &Session::releaseRequested);
        send(Input::Move, outside);
        remoteClick("closeFileTransfer");
        viewer.sendInput({Input::KeyDown, VK_ESCAPE});
        viewer.releaseInput();
        QTRY_COMPARE(barrier.size(), 1);
        QCOMPARE(injected, beforePicker);
        QVERIFY(host.transfer()->inputBlocked() && host.transfer()->pickerOpen());
        host.transfer()->setPickerOpen(false);
        viewer.sendInput({Input::KeyDown, VK_ESCAPE});
        viewer.sendInput({Input::KeyUp, VK_ESCAPE});
        QTRY_VERIFY(!host.transfer()->inputBlocked());
        send(Input::Down, center);
        send(Input::Up, center);
        QTRY_VERIFY(help->property("visible").toBool());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void systemResolutionLifecycle()
    {
        // Keep Windows untouched. Use a real session, worker, and frame ACKs
        // with a simulated display driver that can lose one frame on a switch.
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.configureVideo(720, 30, 8, 2, false);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow a, b;
        DesktopView local, remote;
        const QSize original(1920, 1080);
        const QList<QSize> modes{original, {1280, 960}, {1280, 720}};
        std::atomic<int> current{0};
        std::atomic<bool> unavailable{false};
        bool rejectFirstRestore = true;
        QList<Input> injected;
        QList<QSize> switches;
        auto driver = std::make_unique<DisplayMode>(DisplayMode::Backend{
            [] { return QStringLiteral("simulated"); },
            [&](const QString &, quint32 index, DEVMODEW &out) {
                if (index == ENUM_CURRENT_SETTINGS) index = current.load();
                if (index >= quint32(modes.size())) return false;
                out.dmPelsWidth = modes[index].width();
                out.dmPelsHeight = modes[index].height();
                out.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
                return true;
            },
            [&](const QString &, DEVMODEW &mode, quint32 flags) -> LONG {
                const QSize size(int(mode.dmPelsWidth), int(mode.dmPelsHeight));
                if (!modes.contains(size)) return DISP_CHANGE_BADMODE;
                if (flags == CDS_TEST) return DISP_CHANGE_SUCCESSFUL;
                if (flags != 0) return DISP_CHANGE_BADFLAGS;
                if (size == original && rejectFirstRestore) {
                    rejectFirstRestore = false;
                    return DISP_CHANGE_FAILED;
                }
                current = int(modes.indexOf(size));
                switches.append(size);
                unavailable = true;
                return DISP_CHANGE_SUCCESSFUL;
            }});
        Bridge sender(host, local, a, [&](QString &error, bool, bool refresh) {
            if (unavailable.exchange(false)) {
                error = "temporary transition";
                return QImage();
            }
            if (!refresh) return QImage();
            QImage image(modes.at(current.load()), QImage::Format_RGB32);
            image.fill(Qt::darkBlue);
            return image;
        }, [&](const Input &in) { injected.append(in); return true; }, std::move(driver));
        Bridge receiver(viewer, remote, b, [](QString &, bool, bool) { return QImage(); },
                          [](const Input &) { return false; });
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.desktopPixels(), original);
        QTRY_COMPARE(remote.frameSize(), QSize(1280, 720));
        connect(&viewer, &Session::desktopPixelsChanged, &viewer, [&] {
            if (viewer.desktopPixels() == QSize(1280, 960)) {
                viewer.sendInput({Input::Down, 1, 50, 60});
                viewer.sendInput({Input::Up, 1, 50, 60});
            }
        });
        viewer.requestDesktopMode({1280, 960});
        QTRY_COMPARE(viewer.desktopPixels(), QSize(1280, 960));
        QTRY_COMPARE(remote.frameSize(), QSize(960, 720));
        QCOMPARE(host.state(), Session::Sharing);
        viewer.sendInput({Input::KeyDown, 65});
        viewer.sendInput({Input::KeyUp, 65});
        QTRY_COMPARE(injected.size(), 2);
        QCOMPARE(injected.first().action, Input::KeyDown);
        viewer.requestDesktopMode({});
        QTRY_COMPARE(viewer.desktopPixels(), original);
        QVERIFY(!rejectFirstRestore);
        QVERIFY(!viewer.notice().contains("未能恢复"));
        QTRY_COMPARE(remote.frameSize(), QSize(1280, 720));
        viewer.requestDesktopMode({1280, 720});
        QTRY_COMPARE(viewer.desktopPixels(), QSize(1280, 720));
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(current.load(), 0);
        QCOMPARE(switches, (QList<QSize>{{1280, 960}, original, {1280, 720}, original}));
    }

    void staticDesktopResolution()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.configureVideo(1080, 30, 12, 2, false);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow a, b;
        DesktopView local, remote;
        std::atomic<bool> missingPointer{false};
        Bridge hostBridge(host, local, a, [&](QString &, bool includePointer, bool refresh) {
            if (!includePointer) missingPointer = true;
            if (!refresh) return QImage();
            QImage image(1920, 1080, QImage::Format_RGB32);
            image.fill(Qt::darkBlue);
            return image;
        }, [](const Input &) { return false; });
        Bridge viewerBridge(viewer, remote, b, [](QString &, bool, bool) { return QImage(); },
                            [](const Input &) { return false; });
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false);
        QTRY_COMPARE(remote.frameSize(), QSize(1920, 1080));
        viewer.requestDisplay({1280, 800});
        QTRY_COMPARE(remote.frameSize(), QSize(1280, 720));
        viewer.requestDisplay({});
        QTRY_COMPARE(remote.frameSize(), QSize(1920, 1080));
        QVERIFY(!missingPointer.load());
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void concurrentDesktops()
    {
        QTemporaryDir tmp;
        Identity identity;
        QVERIFY(tmp.isValid() && identity.open(tmp.filePath("identity.pem")));
        RelayServer relay(QByteArray{});
        PunchServer punch;
        Directory directory(relay, punch);
        directory.registrationOpen = true;
        QVERIFY(relay.listen(QHostAddress::LocalHost, 0));
        QVERIFY(directory.setup(tmp.filePath("accounts.json"), identity.certificate, identity.key));
        QVERIFY(listenTestHub(directory, punch, QHostAddress::LocalHost));
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0, tmp.filePath("h.dat")), first(loop, 0, tmp.filePath("a.dat")),
                second(loop, 0, tmp.filePath("b.dat"));
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("session", &host);
        engine.load(QUrl("qrc:/qml/Main.qml"));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        window->resize(window->minimumSize());
        QTRY_VERIFY(window->isExposed());
        auto *view = window->findChild<DesktopView *>("desktopView");
        QVERIFY(view);
        QList<Input> sent;
        bool deliverClicks = true;
        Bridge bridge(host, *view, *window, [](QString &, bool, bool) {
            QImage image(320, 180, QImage::Format_RGB32);
            image.fill(Qt::cyan);
            return image;
        }, [&](const Input &in) {
            sent.append(in);
            // Exercise the full input guard, then deliver clicks to the
            // offscreen QML window after network dispatch, like SendInput.
            if (deliverClicks && (in.action == Input::Down || in.action == Input::Up)) {
                QMetaObject::invokeMethod(window, [window, in] {
                    const QPoint p(in.x, in.y);
                    if (in.action == Input::Down) QTest::mousePress(window, Qt::LeftButton, {}, p);
                    else QTest::mouseRelease(window, Qt::LeftButton, {}, p);
                }, Qt::QueuedConnection);
            }
            return true;
        });
        auto login = [&](Session &s, const QString &name, bool create) {
            s.account()->login("127.0.0.1:" + QString::number(directory.serverPort()), identity.pin(),
                               "group", "local-test-only", name, create);
            QTRY_VERIFY(s.account()->online());
        };
        login(host, "测试主机", true);
        login(first, "个人笔记本", false);
        login(second, "工作电脑", false);
        host.account()->setAllowSameAccountControl(false);
        QTRY_COMPARE(first.account()->devices().size(), 3);
        QSignalSpy framesA(&first, &Session::frameReceived), framesB(&second, &Session::frameReceived);
        connect(&first, &Session::frameReceived, &first, &Session::frameDecoded);
        connect(&second, &Session::frameReceived, &second, &Session::frameDecoded);
        first.account()->call(host.account()->id());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_VERIFY(framesA.size() >= 2);
        QTRY_VERIFY(first.clipboardActive());

        waitForLayout(window);
        auto *manage = window->findChild<QQuickItem *>("manageControllers");
        QVERIFY(manage && manage->isVisible());
        const auto remoteClick = [&](QQuickItem *item) {
            const auto p = item->mapToScene(item->boundingRect().center()).toPoint();
            first.sendInput({Input::Down, 1, quint16(p.x()), quint16(p.y())});
            first.sendInput({Input::Up, 1, quint16(p.x()), quint16(p.y())});
        };
        remoteClick(manage);
        QTRY_VERIFY(popupOpen(window, "controllerPanel"));
        QTRY_VERIFY(!first.clipboardActive());
        waitForLayout(window);
        sent.clear();
        first.sendInput({Input::Move, 0, 20, 30});
        QTRY_COMPARE(sent.size(), 1);
        QCOMPARE(sent.last(), (Input{Input::Move, 0, 20, 30}));
        auto *disconnectButton = deviceAction(window->contentItem(),
            "disconnectController_" + host.controllers().first().toMap()["id"].toString());
        QVERIFY(disconnectButton);
        remoteClick(disconnectButton);
        QTRY_VERIFY(!popupOpen(window, "controllerPanel"));
        QTRY_VERIFY(first.clipboardActive());
        first.sendInput({Input::Move, 0, 40, 50});
        QTRY_COMPARE(sent.size(), 2);
        QCOMPARE(sent.last(), (Input{Input::Move, 0, 40, 50}));
        QCOMPARE(first.state(), Session::Viewing);
        deliverClicks = false;
        sent.clear();

        first.sendInput({Input::KeyDown, 17});
        QTRY_COMPARE(sent.size(), 1);
        second.account()->call(host.account()->id());
        QTRY_VERIFY(popupOpen(window, "controllerPanel"));
        QTRY_VERIFY(!first.clipboardActive());
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent.last().action, Input::KeyUp);
        QSignalSpy released(&host, &Session::releaseRequested);
        first.sendInput({Input::KeyDown, VK_RETURN});
        first.sendInput({Input::KeyUp, VK_RETURN});
        first.sendInput({Input::Move, 0, 20, 30});
        first.sendInput({Input::Down, 1, 20, 30});
        first.sendInput({Input::Up, 1, 20, 30});
        first.sendInput({Input::KeyDown, VK_ESCAPE});
        first.sendInput({Input::KeyUp, VK_ESCAPE});
        first.releaseInput();
        QTRY_VERIFY(!released.isEmpty());
        waitForLayout(window);
        QCOMPARE(sent.size(), 2);
        QVERIFY(popupOpen(window, "controllerPanel") && host.pendingController());
        QVERIFY(framesB.isEmpty());
        preview(window, "multi-control.png");
        const auto rows = host.controllers();
        QCOMPARE(rows.size(), 2);
        auto clickRow = [&](const QString &action, int index) {
            const auto name = action + "_" + rows.at(index).toMap()["id"].toString();
            selectAction(window, name);
        };
        clickRow("approveController", 1);
        QTRY_VERIFY(framesB.size() >= 2);
        QTRY_VERIFY(!popupOpen(window, "controllerPanel"));
        QCOMPARE(host.controllerCount(), 2);
        QTRY_COMPARE(first.account()->peerControllers(), 2);
        QTRY_COMPARE(second.account()->peerControllers(), 2);
        QVERIFY(!first.clipboardActive() && !second.clipboardActive());
        second.sendInput({Input::Down, 1, 50, 60});
        QTRY_COMPARE(sent.size(), 4);
        first.sendInput({Input::Move, 0, 40, 70});
        QTest::qWait(100);
        QCOMPARE(sent.size(), 4);
        click(window, "manageControllers");
        QTRY_VERIFY(popupOpen(window, "controllerPanel"));
        QCOMPARE(sent.last().action, Input::Up);
        const auto beforeEscape = sent.size();
        second.sendInput({Input::Up, 1, 50, 60});
        second.sendInput({Input::Move, 0, 33, 44});
        second.sendInput({Input::KeyDown, VK_ESCAPE});
        second.sendInput({Input::KeyUp, VK_ESCAPE});
        QTRY_VERIFY(!popupOpen(window, "controllerPanel"));
        second.sendInput({Input::Move, 0, 55, 66});
        QTRY_COMPARE(sent.size(), beforeEscape + 2);
        QCOMPARE(sent.at(beforeEscape), (Input{Input::Move, 0, 33, 44}));
        QCOMPARE(sent.last(), (Input{Input::Move, 0, 55, 66}));
        click(window, "manageControllers");
        QTRY_VERIFY(popupOpen(window, "controllerPanel"));
        waitForLayout(window);
        clickRow("disconnectController", 0);
        QTRY_COMPARE(first.state(), Session::Idle);
        QCOMPARE(host.state(), Session::Sharing);
        click(window, "closeControllers");
        QTRY_VERIFY(second.clipboardActive());
        QTRY_COMPARE(second.account()->peerControllers(), 1);
        first.account()->call(host.account()->id());
        QTRY_VERIFY(popupOpen(window, "controllerPanel"));
        first.stop();
        QTRY_VERIFY(!popupOpen(window, "controllerPanel"));
        QTRY_VERIFY(second.clipboardActive());
        const auto before = framesB.size();
        QTRY_VERIFY(framesB.size() > before + 1);
        second.sendInput({Input::KeyDown, 65});
        QTRY_COMPARE(sent.last().action, Input::KeyDown);
        click(window, "stopSharing");
        QTRY_COMPARE(second.state(), Session::Idle);
        QCOMPARE(sent.last().action, Input::KeyUp);
        QCOMPARE(host.state(), Session::Idle);
    }

    void simulatedDesktop()
    {
        // Exercise both media threads, TLS, frame acknowledgements, and release
        // on disconnect. Only the Windows device boundaries are substituted.
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow a, b;
        DesktopView local, remote;
        std::atomic<int> captured{0};
        std::atomic<bool> secondPointer{false};
        QList<Input> sent;
        Bridge hostBridge(host, local, a, [&](QString &, bool includePointer, bool) {
            if (includePointer) secondPointer = true;
            ++captured;
            QImage image(1366, 768, QImage::Format_RGB32);
            image.fill(Qt::cyan);
            return image;
        }, [&](const Input &in) { sent.append(in); return true; });
        Bridge viewerBridge(viewer, remote, b, [](QString &, bool, bool) { return QImage(); },
                            [](const Input &) { return false; });
        QSignalSpy frames(&viewer, &Session::frameReceived);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        QTest::qWait(120);
        QCOMPARE(captured.load(), 0);
        host.approve(true);
        QTRY_VERIFY(frames.count() >= 3);
        QVERIFY(!secondPointer.load());
        QCOMPARE(remote.frameSize(), QSize(1366, 768));
        viewer.sendInput({Input::KeyDown, 65});
        viewer.sendInput({Input::Down, 1, 14323, 765});
        QTRY_COMPARE(sent.size(), 3);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
        QCOMPARE(sent.size(), 5);
        QCOMPARE(sent[3].action, Input::KeyUp);
        QCOMPARE(sent[4].action, Input::Up);
        QVERIFY(remote.frameSize().isEmpty());
        QTest::qWait(100);
        const auto stopped = captured.load();
        QTest::qWait(120);
        QCOMPARE(captured.load(), stopped);
    }

    void replaceExpiredGrab()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.configureVideo(720, 30, 2, 1, false);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow window;
        DesktopView local;
        QSemaphore delayed, resume;
        std::atomic<int> grabs = 0;
        std::atomic<bool> refreshed = false;
        Bridge bridge(host, local, window, [&](QString &, bool, bool refresh) {
            const int n = ++grabs;
            if (n > 3) return QImage();
            if (n == 2) {
                delayed.release();
                resume.tryAcquire(1, 2500);
            }
            if (n == 3) {
                refreshed = refresh;
                if (!refresh) return QImage(); // source has gone idle
            }
            QImage image(640, 360, QImage::Format_RGB32);
            image.fill(n == 1 ? Qt::black : n == 2 ? Qt::red : Qt::white);
            return image;
        }, [](const Input &) { return true; });
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy inputs(&host, &Session::inputReceived);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(frames.size(), 1);
        viewer.frameDecoded();
        QTRY_VERIFY(delayed.available());
        QTest::qWait(40);
        viewer.sendInput({Input::Move, 0, 100, 100});
        QTRY_COMPARE(inputs.size(), 1);
        resume.release();
        QTRY_COMPARE(frames.size(), 2);
        QVERIFY(refreshed.load());
        codec::VideoDecoder decoder;
        for (int i = 0; i < 2; ++i) {
            const auto image = decoder.decode(frames.at(i).at(0).toByteArray(), false);
            QVERIFY(!image.isNull());
            const auto color = image.pixelColor(320, 180);
            QVERIFY(i ? color.green() > 230 : color.green() < 25);
        }
        viewer.frameDecoded();
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void hevcStaticRecovery()
    {
        if (!codec::VideoDecoder::supportsHevc()) {
            if (qEnvironmentVariableIntValue("SR_TEST_REQUIRE_HEVC")) QFAIL("Missing HEVC decoder");
            QSKIP("HEVC hardware required");
        }
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow a, b;
        DesktopView local, remote;
        std::atomic<int> refreshes{0};
        Bridge sender(host, local, a, [&](QString &, bool, bool refresh) {
            if (!refresh) return QImage{};
            ++refreshes;
            QImage image(1280, 720, QImage::Format_RGB32);
            image.fill(Qt::cyan);
            return image;
        }, [](const Input &) { return true; });
        Bridge receiver(viewer, remote, b, [](QString &, bool, bool) { return QImage{}; },
                        [](const Input &) { return true; });
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        QSignalSpy frames(&viewer, &Session::frameReceived);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(false);
        QVERIFY(host.videoSettings().hevc);
        QTRY_VERIFY(!acks.isEmpty());
        QCOMPARE(remote.frameSize(), QSize(1280, 720));
        if (!host.videoSettings().hevc) {
            if (qEnvironmentVariableIntValue("SR_TEST_REQUIRE_HEVC")) QFAIL("Missing HEVC encoder");
            QVERIFY(!frames.first()[1].toBool());
            QSKIP("HEVC encoder unavailable, local fallback succeeded");
        }
        QVERIFY(frames.first()[1].toBool());
        QVERIFY(viewer.backend().startsWith("H.265"));
        QTRY_VERIFY(host.canSendFrame());
        const int before = acks.size();
        // Two in-flight, invalid AUs. Send one rejection and retire both
        // in FIFO order, then display the forced AVC IDR on an idle desktop.
        host.sendFrame("HEVCinvalid-1");
        QVERIFY(host.canSendFrame());
        host.sendFrame("HEVCinvalid-2");
        QTRY_VERIFY(acks.size() >= before + 3);
        QVERIFY(acks.at(before)[0].toBool() && acks.at(before + 1)[0].toBool());
        QVERIFY(!acks.at(before + 2)[0].toBool());
        QVERIFY(!host.videoSettings().hevc);
        QVERIFY(host.backend().startsWith("H.264"));
        QVERIFY(viewer.backend().startsWith("H.264"));
        QVERIFY(!frames.last()[1].toBool());
        QCOMPARE(refreshes.load(), 2);
        QCOMPARE(viewer.state(), Session::Viewing);
        QCOMPARE(host.state(), Session::Sharing);
    }

    void refinementWaitsForAck()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.configureVideo(720, 30, 2, 3, true); // This fixture uses an AVC-only decoder.
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        QQuickWindow window;
        DesktopView local;
        std::atomic<bool> changed = false;
        Bridge bridge(host, local, window, [&](QString &, bool, bool refresh) {
            if (!refresh && !changed.exchange(false)) return QImage();
            QImage image(1280, 720, QImage::Format_RGB32);
            image.fill(refresh ? Qt::black : Qt::white);
            return image;
        }, [](const Input &) { return true; });
        QSignalSpy frames(&viewer, &Session::frameReceived);
        QSignalSpy inputs(&host, &Session::inputReceived);
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(frames.count(), 1);
        QTest::qWait(480); // Enough time to refine, but no ACK yet.
        QCOMPARE(frames.count(), 1);
        viewer.sendInput({Input::Move, 0, 420, 200});
        QTRY_COMPARE(inputs.count(), 1);
        viewer.frameDecoded();
        QTRY_COMPARE(acks.count(), 1);
        QTest::qWait(90); // Still within the input cooldown.
        QCOMPARE(frames.count(), 1);
        if (qEnvironmentVariableIntValue("SR_REQUIRE_LIVE_RATE") == 1) {
            QTRY_COMPARE(frames.count(), 2);
            QTest::qWait(225); // Do not build up outstanding refinements.
            QCOMPARE(frames.count(), 2);
        }
        // A changed picture is allowed to use the second window slot even
        // while the optional picture's ACK is outstanding.
        changed = true;
        codec::VideoDecoder receiver;
        int consumed = 0;
        const auto whiteArrived = [&] {
            while (consumed < frames.count()) {
                auto image = receiver.decode(frames.at(consumed++).at(0).toByteArray(), false);
                if (image.isNull()) return false;
                if (image.pixelColor(400, 320).green() > 180) return true;
            }
            return false;
        };
        bool white = false;
        QTRY_VERIFY(white || (white = whiteArrived()));
        QCOMPARE(host.state(), Session::Sharing);
        viewer.stop();
        QTRY_COMPARE(host.state(), Session::Idle);
    }

    void staticQuality()
    {
        if (qEnvironmentVariableIntValue("SR_STILL_BENCHMARK") != 1) return;
        const QImage document = scrollingDocument();
        QVERIFY(!document.isNull());
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        for (int height : {1080, 720}) for (int offset : {0, 23, 46}) {
            const int kbps = height == 1080 ? 4000 : 2000;
            StillTrial trial{document, offset, {}};
            QElapsedTimer timeline;
            Session host(loop, 0);
            host.configureVideo(height, height == 1080 ? 45 : 30, height == 1080 ? 3 : 1, 3, false);
            host.host("127.0.0.1");
            VideoLink link;
            QVERIFY(link.listen(QHostAddress::LocalHost));
            Session viewer(loop, link.serverPort());
            QQuickWindow a, b;
            DesktopView local, remote;
            Bridge sender(host, local, a, [&](QString &, bool, bool refresh) {
                return trial.capture(int(timeline.elapsed()), refresh);
            }, [](const Input &) { return true; });
            Bridge receiver(viewer, remote, b, [](QString &, bool, bool) { return QImage(); },
                            [](const Input &) { return true; });
            viewer.join("127.0.0.1", host.code());
            QTRY_VERIFY(link.hasPendingConnections());
            link.forward(host.listeningPort(), timeline, kbps);
            QTRY_COMPARE(host.state(), Session::Authorizing);
            QEventLoop events;
            connect(&viewer, &Session::frameReceived, &events, [&](const QByteArray &packet) {
                trial.samples.append({timeline.elapsed(), packet});
            });
            timeline.start();
            host.approve(false);
            QTimer::singleShot(StillTrial::boundaries[6], Qt::PreciseTimer, &events, &QEventLoop::quit);
            events.exec();
            link.stop();
            QCOMPARE(viewer.state(), Session::Viewing);
            QCOMPARE(remote.frameSize().height(), height);
            qInfo() << "still backend" << host.backend() << viewer.backend();
            QVERIFY2(host.backend() == QStringLiteral("H.264 · MF 硬编"),
                     "Static quality comparison requires the native hardware encoder");
            host.stop();
            viewer.stop();
            trial.report(height, kbps);
        }
    }

    void adaptiveQuality()
    {
        const int runs = qEnvironmentVariableIntValue("SR_ADAPTIVE_RUNS");
        if (runs < 1) return;
        const auto doc = scrollingDocument();
        QVERIFY(!doc.isNull());
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        for (int n = 0; n < std::min(3, runs); ++n) {
            AdaptiveTrial trial(doc, n * 23);
            QElapsedTimer timeline;
            // Optional real Qt render sink for the TLS test. Keep the
            // windows hidden and the regular software test unchanged.
            const bool render = qEnvironmentVariableIntValue("SR_ADAPTIVE_RENDER") == 1;
            Microsoft::WRL::ComPtr<ID3D11Texture2D> output;
            QQuickRenderControl control;
            std::unique_ptr<QQuickWindow> scene;
            QList<int> draws;
            Session host(loop, 0);
            host.configureVideo(1080, 60, 12, 3, true); // Preserve the AVC benchmark baseline.
            host.host("127.0.0.1");
            VideoLink link;
            QVERIFY(link.listen(QHostAddress::LocalHost));
            Session viewer(loop, link.serverPort());
            QQuickWindow a, b;
            DesktopView local, remote;
            QTimer repaint;
            if (render) {
                scene = std::make_unique<QQuickWindow>(&control);
                const QSize size(1920, 1080);
                scene->setGeometry(QRect({}, size));
                scene->contentItem()->setSize(size);
                remote.setParentItem(scene->contentItem());
                remote.setSize(size);
                QVERIFY(control.initialize());
                auto *rhi = scene->rendererInterface();
                QCOMPARE(rhi->graphicsApi(), QSGRendererInterface::Direct3D11);
                auto *device = static_cast<ID3D11Device *>(rhi->getResource(
                    scene.get(), QSGRendererInterface::DeviceResource));
                QVERIFY(device);
                D3D11_TEXTURE2D_DESC d{};
                d.Width = size.width();
                d.Height = size.height();
                d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
                d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                QVERIFY(SUCCEEDED(device->CreateTexture2D(&d, nullptr, &output)));
                scene->setRenderTarget(QQuickRenderTarget::fromD3D11Texture(output.Get(), d.Format, size));
                const auto draw = [&] {
                    control.polishItems();
                    control.beginFrame();
                    control.sync();
                    control.render();
                    control.endFrame();
                    if (timeline.isValid() && !remote.frameSize().isEmpty()) draws.append(int(timeline.elapsed()));
                };
                remote.present(doc.copy(0, 0, size.width(), size.height()));
                draw();
                remote.present({});
                draw();
                repaint.setSingleShot(true);
                connect(&repaint, &QTimer::timeout, &remote, draw);
                connect(&control, &QQuickRenderControl::sceneChanged, &repaint, [&] { repaint.start(0); });
            }
            Bridge sender(host, local, a, [&](QString &, bool, bool) {
                return trial.grab(int(timeline.elapsed()));
            }, [](const Input &) { return true; });
            Bridge receiver(viewer, remote, b, [](QString &, bool, bool) { return QImage(); },
                            [](const Input &) { return true; });
            viewer.join("127.0.0.1", host.code());
            QTRY_VERIFY(link.hasPendingConnections());
            link.forward(host.listeningPort(), timeline, 0,
                         trial.weak ? AdaptiveTrial::weakCapacity : AdaptiveTrial::capacity);
            QTRY_COMPARE(host.state(), Session::Authorizing);
            int previous = 12000;
            QSet<QString> encoders, decoders;
            QEventLoop events;
            connect(&host, &Session::statsChanged, &events, [&] {
                if (!timeline.isValid() || host.state() != Session::Sharing) return;
                const auto second = timeline.elapsed() / 1000;
                if (second >= AdaptiveTrial::seconds) return;
                auto &p = trial.periods[second];
                if (second >= 2) {
                    encoders.insert(host.backend());
                    decoders.insert(viewer.backend());
                }
                auto s = host.videoSettings();
                p.changes += s.bitrateKbps != previous;
                p.target = previous = s.bitrateKbps;
                p.fps = s.fps;
                p.height = s.height;
            });
            connect(&viewer, &Session::frameReceived, &events, [&](const QByteArray &packet) {
                const auto at = int(timeline.elapsed());
                if (at < AdaptiveTrial::seconds * 1000) trial.samples.append({at, packet});
            });
            timeline.start();
            host.approve(false);
            QTimer::singleShot(AdaptiveTrial::seconds * 1000, Qt::PreciseTimer, &events, &QEventLoop::quit);
            events.exec();
            link.stop();
            QCOMPARE(viewer.state(), Session::Viewing);
            QVERIFY(!remote.frameSize().isEmpty());
            qInfo() << "adaptive backend" << encoders << decoders << "lost ms" << link.lostMs;
            if (render) {
                repaint.stop();
                QVERIFY(draws.size() > 1);
                QList<int> gaps;
                for (int i = 1; i < draws.size(); ++i) gaps.append(draws[i] - draws[i - 1]);
                std::sort(gaps.begin(), gaps.end());
                qInfo() << "render submissions" << draws.size() << "received" << trial.samples.size()
                        << "gap p95/max ms" << gaps[gaps.size() * 95 / 100] << gaps.last();
                QCOMPARE(viewer.backend().contains("GPU"),
                         qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_GPU_DISPLAY") != 1);
                control.invalidate();
            }
            QCOMPARE(encoders.size(), 1);
            QCOMPARE(decoders.size(), 1);
            host.stop();
            viewer.stop();
            trial.report(link.forwarded);
        }
    }

    void bandwidthStep()
    {
        if (qEnvironmentVariableIntValue("SR_STEP_BENCHMARK") != 1) return;
        const QImage document = scrollingDocument(330);
        QVERIFY(!document.isNull());
        for (int offset : {0, 23, 46}) {
            const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
            Session host(loop, 0);
            host.configureVideo(1080, 60, 12, 3, true);
            host.host("127.0.0.1");
            VideoLink link;
            QVERIFY(link.listen(QHostAddress::LocalHost));
            Session viewer(loop, link.serverPort());
            QQuickWindow a, b;
            DesktopView local, remote;
            QElapsedTimer timeline;
            Bridge sender(host, local, a, [&](QString &, bool, bool) {
                const int top = offset + int(timeline.elapsed() * 270 / 1000);
                return document.copy(0, top, 1920, 1080);
            }, [](const Input &) { return true; });
            Bridge receiver(viewer, remote, b, [](QString &, bool, bool) { return QImage(); },
                            [](const Input &) { return true; });

            viewer.join("127.0.0.1", host.code());
            QTRY_VERIFY(link.hasPendingConnections());
            link.forward(host.listeningPort(), timeline);
            QTRY_COMPARE(host.state(), Session::Authorizing);
            QEventLoop events;
            QList<qint64> gaps;
            qint64 last = 0, bytes = 0;
            int peak = 0, slow = 0, minKbps = 12000;
            connect(&viewer, &Session::frameReceived, &events, [&](const QByteArray &packet) {
                const auto now = timeline.elapsed();
                if (now >= 3000) {
                    gaps.append(now - last);
                    slow += now - last > 250;
                    peak = qMax(peak, int(packet.size()));
                    bytes += packet.size();
                    minKbps = qMin(minKbps, host.videoSettings().bitrateKbps);
                }
                last = now;
            });
            timeline.start();
            host.approve(false);
            QTimer::singleShot(18000, Qt::PreciseTimer, &events, &QEventLoop::quit);
            events.exec();
            link.stop();
            const auto ms = timeline.elapsed() - 3000;
            QCOMPARE(viewer.state(), Session::Viewing);
            QVERIFY(!gaps.isEmpty() && !remote.frameSize().isEmpty());
            std::sort(gaps.begin(), gaps.end());
            qInfo() << "step offset" << offset << "fps" << 1000.0 * gaps.size() / ms
                    << "kbps" << 8 * bytes / ms << "peak bytes" << peak
                    << "p95/max ms" << gaps[gaps.size() * 95 / 100] << gaps.last()
                    << "over250" << slow << "lowest target kbps" << minKbps
                    << "final" << host.videoSettings().bitrateKbps << host.backend();
            host.stop();
            viewer.stop();
        }
    }

    void syntheticThroughput()
    {
        if (qEnvironmentVariableIntValue("SR_STREAM_BENCHMARK") != 1) return;
        // A deterministic moving block with real worker threads, TLS loopback
        // and decoder ACKs. Excludes the OS capture and monitor scan-out.
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        for (const auto &[height, rate] : {std::pair{1080, 60}, {1440, 60}, {1080, 120}}) {
            Session host(loop, 0);
            host.configureVideo(height, rate, height == 1440 ? 24 : 12, 0, true);
            host.host("127.0.0.1");
            Session viewer(loop, host.listeningPort());
            QQuickWindow a, b;
            DesktopView local, remote;
            const QSize size(height * 16 / 9, height);
            QImage image(size, QImage::Format_RGB32);
            image.fill(Qt::darkGray);
            int sequence = 0;
            Bridge hostBridge(host, local, a, [&](QString &, bool, bool) {
                ++sequence;
                QPainter painter(&image);
                painter.fillRect((sequence * 45) % size.width(), (sequence * 25) % height,
                    size.width() / 5, height / 6, QColor::fromHsv((sequence * 13) % 360, 200, 230));
                painter.end();
                return image;
            }, [](const Input &) { return true; });
            Bridge viewerBridge(viewer, remote, b, [](QString &, bool, bool) { return QImage(); },
                                [](const Input &) { return true; });
            viewer.join("127.0.0.1", host.code());
            QTRY_COMPARE(host.state(), Session::Authorizing);
            host.approve(false);
            QEventLoop events;
            QTimer::singleShot(1000, &events, &QEventLoop::quit);
            events.exec();
            QCOMPARE(remote.frameSize(), size);
            QElapsedTimer timer;
            QList<qint64> intervals;
            qint64 last = 0;
            int peakFrame = 0;
            connect(&viewer, &Session::frameReceived, &events, [&](const QByteArray &bytes) {
                const qint64 now = timer.nsecsElapsed();
                intervals.append((now - last) / 1000);
                last = now;
                peakFrame = qMax(peakFrame, int(bytes.size()));
            });
            timer.start();
            QTimer::singleShot(10000, Qt::PreciseTimer, &events, &QEventLoop::quit);
            events.exec();
            const auto average = 1000.0 * intervals.size() / timer.elapsed();
            QVERIFY(!intervals.isEmpty());
            std::sort(intervals.begin(), intervals.end());
            qInfo() << size << "target" << rate << "received fps" << average
                    << "interval p50/p95/max us" << intervals[intervals.size()/2]
                    << intervals[intervals.size()*95/100] << intervals.last() << "peak bytes" << peakFrame
                    << "last decoded fps" << viewer.fps() << host.backend() << viewer.backend()
                    << "last profile" << host.streamInfo();
            QVERIFY(average > 0 && viewer.fps() > 0);
            QCOMPARE(viewer.state(), Session::Viewing);
            host.stop();
            QTRY_COMPARE(viewer.state(), Session::Idle);
        }
    }
};

QTEST_MAIN(UiTests)
#include "ui_tests.moc"
