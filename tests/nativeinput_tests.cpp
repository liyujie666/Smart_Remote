#include "nativeinput.h"
#include "session.h"
#include <QtTest>
#include <windows.h>
#include "fullscreenkeys.h"

using wire::Input;

namespace {
constexpr wchar_t TestClass[] = L"SmartRemoteNativeInputTest";

// Hidden windows allow real hit testing and movement without changing the
// desktop or sending OS input. Only selected tests override WM_NCHITTEST.
LRESULT CALLBACK testWindowProc(HWND window, UINT message, WPARAM w, LPARAM l)
{
    const auto hit = GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCHITTEST && hit) return hit;
    return DefWindowProcW(window, message, w, l);
}

Input at(Input::Action action, QPoint point)
{
    const auto axis = [](int pos, int extent) {
        return quint16((qint64(pos) * 65536 + extent - 1) / extent);
    };
    return {action, quint8(action != Input::Move),
            axis(point.x(), GetSystemMetrics(SM_CXSCREEN)),
            axis(point.y(), GetSystemMetrics(SM_CYSCREEN))};
}

QPoint topLeft(HWND window)
{
    RECT rect{};
    GetWindowRect(window, &rect);
    return {rect.left, rect.top};
}
}

class NativeInputTests : public QObject {
    Q_OBJECT
    HWND normal = nullptr;
    HWND zoomed = nullptr;
    HWND target = nullptr;
    QList<Input> injected;
    QList<int> changes;
    NativeInput sink{
        [this](const Input &in) { injected.append(in); return true; },
        [this](int, int) { return reinterpret_cast<quintptr>(target); },
        [this](quintptr id, int mode) {
            changes.append(mode);
            return id == reinterpret_cast<quintptr>(target);
        }
    };
private slots:
    void initTestCase()
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = testWindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = TestClass;
        QVERIFY(RegisterClassW(&wc));
        normal = CreateWindowExW(0, TestClass, L"", WS_OVERLAPPEDWINDOW,
                                 0, 0, 400, 300, nullptr, nullptr, wc.hInstance, nullptr);
        zoomed = CreateWindowExW(0, TestClass, L"", WS_OVERLAPPEDWINDOW | WS_MAXIMIZE,
                                 0, 0, 400, 300, nullptr, nullptr, wc.hInstance, nullptr);
        QVERIFY(normal && zoomed && IsZoomed(zoomed));
    }

    void cleanupTestCase()
    {
        DestroyWindow(normal);
        DestroyWindow(zoomed);
        UnregisterClassW(TestClass, GetModuleHandleW(nullptr));
    }

    void init()
    {
        sink.release();
        sink.resetLocalMouse();
        injected.clear();
        changes.clear();
        target = normal;
        SetWindowLongPtrW(normal, GWLP_USERDATA, 0);
        SetWindowPos(normal, nullptr, 50, 50, 400, 300, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void fullscreenChords()
    {
        FullscreenKeys keys;
        const auto stroke = [&](DWORD vk, DWORD flags = 0) {
            const auto result = keys.process(vk, flags);
            QCOMPARE(result.route, FullscreenKeys::Remote);
            QVERIFY(sink.apply(result.input));
        };
        stroke(VK_LCONTROL);
        stroke(VK_LSHIFT);
        stroke('A');
        stroke('A', LLKHF_UP);
        stroke(VK_LSHIFT, LLKHF_UP);
        stroke(VK_LCONTROL, LLKHF_UP);
        stroke(VK_LMENU);
        stroke(VK_TAB, LLKHF_ALTDOWN);
        stroke(VK_TAB, LLKHF_ALTDOWN); // auto-repeat
        stroke(VK_TAB, LLKHF_UP | LLKHF_ALTDOWN);
        stroke(VK_LMENU, LLKHF_UP);
        QVERIFY(!keys.held());
        sink.release();
        QCOMPARE(injected, (QList<Input>{
            {Input::KeyDown, VK_LCONTROL}, {Input::KeyDown, VK_LSHIFT}, {Input::KeyDown, 'A'},
            {Input::KeyUp, 'A'}, {Input::KeyUp, VK_LSHIFT}, {Input::KeyUp, VK_LCONTROL},
            {Input::KeyDown, VK_LMENU}, {Input::KeyDown, VK_TAB}, {Input::KeyDown, VK_TAB},
            {Input::KeyUp, VK_TAB}, {Input::KeyUp, VK_LMENU}
        }));
    }

    void fullscreenEscapeAndRelease()
    {
        FullscreenKeys keys;
        QCOMPARE(keys.process(VK_TAB, LLKHF_UP).route, FullscreenKeys::Local);
        QCOMPARE(keys.process('X', LLKHF_INJECTED).route, FullscreenKeys::Local);
        QCOMPARE(keys.process(255).route, FullscreenKeys::Local);
        const auto ctrl = keys.process(VK_RCONTROL, LLKHF_EXTENDED);
        QCOMPARE(ctrl.route, FullscreenKeys::Remote);
        QCOMPARE(ctrl.input, (Input{Input::KeyDown, VK_RCONTROL, 0, 0, 1}));
        QVERIFY(sink.apply(ctrl.input));
        QCOMPARE(keys.process(VK_MENU, LLKHF_INJECTED).route, FullscreenKeys::Local);
        QCOMPARE(keys.process(VK_HOME, LLKHF_EXTENDED).route, FullscreenKeys::Remote);
        QCOMPARE(keys.process(VK_HOME, LLKHF_EXTENDED | LLKHF_UP).route, FullscreenKeys::Remote);
        QCOMPARE(keys.process(VK_LMENU).route, FullscreenKeys::Remote);
        QCOMPARE(keys.process(VK_HOME, LLKHF_EXTENDED).route, FullscreenKeys::Leave);
        QCOMPARE(keys.process(VK_HOME, LLKHF_EXTENDED).route, FullscreenKeys::Suppress);
        keys = {};
        sink.release();
        QCOMPARE(injected.last(), (Input{Input::KeyUp, VK_RCONTROL, 0, 0, 1}));
        QCOMPARE(keys.process(VK_RCONTROL, LLKHF_EXTENDED | LLKHF_UP).route, FullscreenKeys::Local);
        QCOMPARE(keys.process(VK_HOME, LLKHF_EXTENDED).route, FullscreenKeys::Remote);
    }

    void localMoveInterruptsRemoteDrag()
    {
        target = nullptr;
        QVERIFY(sink.apply({Input::KeyDown, VK_CONTROL}));
        QVERIFY(sink.apply({Input::Down, 1, 300, 400}));
        injected.clear();
        RAWMOUSE local{};
        local.lLastX = 1;
        sink.observeMouse(local);
        // Release at the current cursor, without positioning or lifting Ctrl.
        QCOMPARE(injected, (QList<Input>{{Input::Up, 1}}));
        injected.clear();
        for (int i = 0; i < 100; ++i) {
            sink.observeMouse(local);
            QVERIFY(sink.apply({Input::Move, 0, quint16(i), 1000}));
        }
        QVERIFY(sink.apply({Input::Up, 1, 300, 400}));
        QVERIFY(sink.apply({Input::Wheel, 0, 500, 900, 120}));
        QVERIFY(sink.apply({Input::Down, 2, 10, 20}));
        QVERIFY(sink.apply({Input::Up, 2, 10, 20}));
        QVERIFY(injected.isEmpty());
        QVERIFY(sink.apply({Input::KeyUp, VK_CONTROL}));
        QVERIFY(sink.apply({Input::KeyDown, 'A'}));
        QVERIFY(sink.apply({Input::KeyUp, 'A'}));
        QCOMPARE(injected, (QList<Input>{{Input::KeyUp, VK_CONTROL}, {Input::KeyDown, 'A'},
                                         {Input::KeyUp, 'A'}}));
    }

    void localHoldAndIdleResume()
    {
        target = nullptr;
        QVERIFY(sink.apply({Input::Down, 1, 100, 200}));
        injected.clear();
        RAWMOUSE local{};
        local.usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN;
        sink.observeMouse(local);
        sink.release(); // Viewer lost focus. Don't release a physical button.
        local.usButtonFlags = RI_MOUSE_RIGHT_BUTTON_UP;
        sink.observeMouse(local);
        QTest::qWait(550);
        QVERIFY(sink.apply({Input::Move, 0, 700, 800}));
        QVERIFY(injected.isEmpty()); // Local left button is still down.
        local.usButtonFlags = RI_MOUSE_LEFT_BUTTON_UP;
        sink.observeMouse(local);
        QVERIFY(sink.apply({Input::Down, 1, 700, 800}));
        QVERIFY(injected.isEmpty());
        QTest::qWait(550);
        QVERIFY(sink.apply({Input::Up, 1, 700, 800}));
        QVERIFY(injected.isEmpty()); // No delayed click or positioning move.
        QVERIFY(sink.apply({Input::Down, 1, 400, 500}));
        QVERIFY(sink.apply({Input::Up, 1, 400, 500}));
        QCOMPARE(injected, (QList<Input>{{Input::Move, 0, 400, 500}, {Input::Down, 1, 400, 500},
                                         {Input::Move, 0, 400, 500}, {Input::Up, 1, 400, 500}}));
    }

    void localWheelCancelsCaptionAndProtectsPanel()
    {
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTCLOSE);
        QVERIFY(sink.apply({Input::Down, 1}));
        RAWMOUSE local{};
        local.usButtonFlags = RI_MOUSE_WHEEL;
        sink.observeMouse(local);
        QCOMPARE(sink.panelAction({Input::Down, 1}), NativeInput::PanelAction::Ignore);
        sink.resetLocalMouse();
        QVERIFY(sink.apply({Input::Up, 1}));
        QVERIFY(changes.isEmpty());
        QVERIFY(injected.isEmpty());
        QCOMPARE(sink.panelAction({Input::Down, 1}), NativeInput::PanelAction::Forward);
    }

    void ignoreEmptyAndInjectedMouseReports()
    {
        RAWMOUSE mouse{};
        sink.observeMouse(mouse);
        mouse.ulExtraInformation = 0x53524d53; // Smart Remote SendInput tag
        mouse.usFlags = MOUSE_MOVE_ABSOLUTE;
        mouse.usButtonFlags = RI_MOUSE_LEFT_BUTTON_DOWN;
        sink.observeMouse(mouse);
        QVERIFY(sink.apply({Input::Move, 0, 200, 300}));
        QCOMPARE(injected.size(), 1);
        mouse.ulExtraInformation = 0;
        mouse.usButtonFlags = 0;
        sink.observeMouse(mouse); // Absolute motion to the top-left pixel.
        QVERIFY(sink.apply({Input::Move, 0, 400, 500}));
        QCOMPARE(injected.size(), 1);
    }

    void captionCommands()
    {
        for (const auto command : {SC_MINIMIZE, SC_MAXIMIZE, SC_RESTORE}) {
            target = command == SC_RESTORE ? zoomed : normal;
            SetWindowLongPtrW(target, GWLP_USERDATA, command == SC_MINIMIZE ? HTMINBUTTON : HTMAXBUTTON);
            QVERIFY(sink.apply({Input::Down, 1}));
            QVERIFY(changes.isEmpty());
            QVERIFY(sink.apply({Input::Up, 1}));
            QCOMPARE(changes, QList<int>{command});
            changes.clear();
            QVERIFY(sink.apply({Input::Up, 1}));
            QVERIFY(changes.isEmpty());
        }
        QVERIFY(injected.isEmpty());
    }

    void nativeCaption()
    {
        // The accessibility rectangles of a hidden Win11 window can be narrower
        // than its actual buttons. Ask Windows for its real hit regions first.
        POINT client{};
        RECT rect{};
        QVERIFY(ClientToScreen(normal, &client));
        QVERIFY(GetWindowRect(normal, &rect));
        const int y = client.y - GetSystemMetrics(SM_CYCAPTION) / 2;
        QMap<int, QList<int>> pixels;
        for (int x = rect.left; x < rect.right; ++x) {
            const auto hit = SendMessageW(normal, WM_NCHITTEST, 0, MAKELPARAM(x, y));
            pixels[int(hit)].append(x);
        }
        for (int hit : {0, HTCAPTION}) {
            SetWindowLongPtrW(normal, GWLP_USERDATA, hit);
            changes.clear();
            for (int button : {HTMINBUTTON, HTMAXBUTTON, HTCLOSE}) {
                const auto region = pixels.value(button);
                QVERIFY(!region.isEmpty());
                const QPoint center(region[region.size() / 2], y);
                QVERIFY(sink.apply(at(Input::Down, center)));
                QVERIFY(sink.apply(at(Input::Up, center)));
            }
            QCOMPARE(changes, (QList<int>{SC_MINIMIZE, SC_MAXIMIZE, SC_CLOSE}));
            QVERIFY(injected.isEmpty());
        }
    }

    void nativeCaptionDrag()
    {
        POINT client{};
        QVERIFY(ClientToScreen(normal, &client));
        const QPoint start(client.x + 100, client.y - GetSystemMetrics(SM_CYCAPTION) / 2);
        const auto origin = topLeft(normal);
        QVERIFY(sink.apply(at(Input::Down, start)));
        QVERIFY(sink.apply(at(Input::Move, start + QPoint(1, 1))));
        QCOMPARE(topLeft(normal), origin);
        QVERIFY(sink.apply(at(Input::Move, start + QPoint(80, 40))));
        QCOMPARE(topLeft(normal), origin + QPoint(80, 40));
        QVERIFY(sink.apply(at(Input::Up, start + QPoint(120, 90))));
        QCOMPARE(topLeft(normal), origin + QPoint(120, 90));
        QVERIFY(injected.isEmpty());
        QVERIFY(changes.isEmpty());
        QVERIFY(!IsWindowVisible(normal));
    }

    void restoreOnDrag()
    {
        target = zoomed;
        SetWindowLongPtrW(zoomed, GWLP_USERDATA, HTCAPTION);
        const QPoint start(120, 20);
        QVERIFY(sink.apply(at(Input::Down, start)));
        QVERIFY(changes.isEmpty());
        QVERIFY(sink.apply(at(Input::Move, start + QPoint(80, 80))));
        QCOMPARE(changes, QList<int>{SC_RESTORE});
        QVERIFY(sink.apply(at(Input::Up, start + QPoint(120, 80))));
        QCOMPARE(changes.size(), 1);
        QVERIFY(injected.isEmpty());
        QVERIFY(!IsWindowVisible(zoomed));
    }

    void failedPositionStillReleases()
    {
        bool rejectMove = false;
        NativeInput probe{[&](const Input &in) {
            injected.append(in);
            return in.action != Input::Move || !rejectMove;
        }};
        QVERIFY(probe.apply({Input::Down, 1}));
        rejectMove = true;
        QVERIFY(!probe.apply({Input::Up, 1}));
        QCOMPARE(injected.last().action, Input::Up);
        QVERIFY(!probe.apply({Input::Down, 1}));
        QCOMPARE(injected.last().action, Input::Move);
        rejectMove = false;
        QVERIFY(probe.apply({Input::Down, 1}));
        QCOMPARE(injected.last().action, Input::Down);
    }

    void failedReleaseIsRetriedBeforeNewInput()
    {
        bool rejectUp = false;
        NativeInput probe{[&](const Input &in) {
            injected.append(in);
            return in.action != Input::Up || !rejectUp;
        }};
        QVERIFY(probe.apply({Input::Down, 1}));
        rejectUp = true;
        QVERIFY(!probe.apply({Input::Up, 1}));
        injected.clear();
        QVERIFY(!probe.apply({Input::Move, 0, 50, 80}));
        QVERIFY(!probe.apply({Input::Down, 2}));
        QCOMPARE(injected.size(), 2);
        for (const auto &in : std::as_const(injected)) {
            QCOMPARE(in.action, Input::Up);
            QCOMPARE(in.code, 1);
        }
        QVERIFY(probe.apply({Input::KeyDown, 65}));
        QVERIFY(probe.apply({Input::KeyUp, 65}));
        QCOMPARE(injected.size(), 4);
        QCOMPARE(injected[2].action, Input::KeyDown);
        QCOMPARE(injected[3].action, Input::KeyUp);
        rejectUp = false;
        injected.clear();
        QVERIFY(probe.apply({Input::Down, 1, 450, 100}));
        QCOMPARE(injected.size(), 3);
        QCOMPARE(injected[0].action, Input::Up);
        QCOMPARE(injected[1].action, Input::Move);
        QCOMPARE(injected[2].action, Input::Down);
        QCOMPARE(injected[2].code, 1);
        probe.release();
        QCOMPARE(injected.last().action, Input::Up);
    }

    void requestedPointIsUsedAtBothEnds()
    {
        QList<QPoint> checked;
        NativeInput probe{[](const Input &) { return false; },
            [&](int x, int y) {
                checked.append(QPoint(x, y));
                return reinterpret_cast<quintptr>(x == 0 ? normal : nullptr);
            }, [](quintptr, int) { return false; }};
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTMINBUTTON);
        QVERIFY(probe.apply({Input::Down, 1, 0, 0}));
        QVERIFY(probe.apply({Input::Up, 1, 65535, 65535}));
        QCOMPARE(checked.size(), 2);
        QCOMPARE(checked.first(), QPoint(0, 0));
        QCOMPARE(checked.last(), QPoint(GetSystemMetrics(SM_CXSCREEN) - 1,
                                        GetSystemMetrics(SM_CYSCREEN) - 1));
    }

    void captionClicksDuringSession()
    {
        const QList<lan::Endpoint> loop{{QHostAddress::LocalHost, 8}};
        Session host(loop, 0);
        host.host("127.0.0.1");
        Session viewer(loop, host.listeningPort());
        connect(&host, &Session::inputReceived, &host, [&](const Input &in) { QVERIFY(sink.apply(in)); });
        connect(&host, &Session::releaseRequested, &host, [&] { sink.release(); });
        connect(&viewer, &Session::frameReceived, &viewer, &Session::frameDecoded);
        QSignalSpy acks(&host, &Session::frameAcknowledged);
        QSignalSpy input(&host, &Session::inputReceived);
        viewer.join("127.0.0.1", host.code());
        QTRY_COMPARE(host.state(), Session::Authorizing);
        host.approve(true);
        QTRY_COMPARE(viewer.state(), Session::Viewing);
        for (const auto command : {SC_MINIMIZE, SC_MAXIMIZE, SC_RESTORE}) {
            target = command == SC_RESTORE ? zoomed : normal;
            changes.clear();
            SetWindowLongPtrW(target, GWLP_USERDATA, command == SC_MINIMIZE ? HTMINBUTTON : HTMAXBUTTON);
            input.clear();
            viewer.sendInput({Input::Down, 1});
            QTRY_COMPARE(input.size(), 1);
            // Even while pressed, the host must keep processing network traffic.
            acks.clear();
            host.sendFrame("frame");
            QTRY_COMPARE(acks.size(), 1);
            viewer.sendInput({Input::Up, 1});
            QTRY_COMPARE(changes, QList<int>{command});
            QCOMPARE(host.state(), Session::Sharing);
            QCOMPARE(viewer.state(), Session::Viewing);
        }
        QTRY_VERIFY(viewer.latency() >= 0);
        QVERIFY(injected.isEmpty());
        host.stop();
        QTRY_COMPARE(viewer.state(), Session::Idle);
    }

    void cancelledPress()
    {
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTCLOSE);
        QVERIFY(sink.apply({Input::Down, 1}));
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTCLIENT);
        QVERIFY(sink.apply({Input::Up, 1}));
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTMINBUTTON);
        QVERIFY(sink.apply({Input::Down, 1}));
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTMAXBUTTON);
        QVERIFY(sink.apply({Input::Up, 1}));
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTMINBUTTON);
        QVERIFY(sink.apply({Input::Down, 1}));
        target = zoomed;
        SetWindowLongPtrW(zoomed, GWLP_USERDATA, HTMINBUTTON);
        QVERIFY(sink.apply({Input::Up, 1}));
        QVERIFY(sink.apply({Input::Down, 1}));
        sink.release();
        QVERIFY(sink.apply({Input::Up, 1}));
        QVERIFY(changes.isEmpty());
        QVERIFY(injected.isEmpty());
    }

    void filePanelTargets()
    {
        using Action = NativeInput::PanelAction;
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTCLIENT);
        QCOMPARE(sink.panelAction({Input::Down, 1}), Action::Dismiss);
        QCOMPARE(sink.panelAction({Input::Down, 2}), Action::Ignore);
        QCOMPARE(sink.panelAction({Input::Wheel}), Action::Ignore);
        QCOMPARE(sink.panelAction({Input::Move}), Action::Forward);
        QCOMPARE(sink.panelAction({Input::Up, 1}), Action::Forward);
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTMAXBUTTON);
        QCOMPARE(sink.panelAction({Input::Down, 1}), Action::Forward);
        // A real HWND outside the client. No input is sent to the desktop.
        target = GetDesktopWindow();
        QCOMPARE(sink.panelAction({Input::Down, 1}), Action::Forward);
        QCOMPARE(sink.panelAction({Input::Wheel}), Action::Forward);
        QVERIFY(injected.isEmpty());
    }

    void otherFrameActions()
    {
        for (int hit : {HTCLOSE, HTSYSMENU, HTCAPTION, HTLEFT, HTMAXBUTTON}) {
            SetWindowLongPtrW(normal, GWLP_USERDATA, hit);
            for (quint8 button = (hit == HTMAXBUTTON || hit == HTCLOSE) ? 2 : 1; button <= 3; ++button) {
                QVERIFY(sink.apply({Input::Down, button}));
                QVERIFY(sink.apply({Input::Up, button}));
            }
        }
        QVERIFY(changes.isEmpty());
        QVERIFY(injected.isEmpty());
    }

    void clientDragStillReleasesOverFrame()
    {
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTCLIENT);
        QVERIFY(sink.apply({Input::Down, 1, 100, 210}));
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTMAXBUTTON);
        QVERIFY(sink.apply({Input::Up, 1, 300, 420}));
        QCOMPARE(injected.size(), 4);
        QCOMPARE(injected[1].action, Input::Down);
        QCOMPARE(injected[3].action, Input::Up);
        QVERIFY(changes.isEmpty());
    }
};

QTEST_GUILESS_MAIN(NativeInputTests)
#include "nativeinput_tests.moc"
