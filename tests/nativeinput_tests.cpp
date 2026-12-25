#include "nativeinput.h"
#include "session.h"
#include <QtTest>
#include <windows.h>

using wire::Input;

namespace {
constexpr wchar_t TestClass[] = L"SmartRemoteNativeInputTest";

// Hidden windows let us exercise Win32 hit tests and the actual posted commands
// without moving the real pointer, sending OS input or changing the desktop.
LRESULT CALLBACK testWindowProc(HWND window, UINT message, WPARAM w, LPARAM l)
{
    if (message == WM_NCHITTEST) return GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_SYSCOMMAND) {
        SetWindowLongPtrW(window, 0, LONG_PTR(w));
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

quint32 takeCommand(HWND window)
{
    MSG msg{};
    return PeekMessageW(&msg, window, WM_SYSCOMMAND, WM_SYSCOMMAND, PM_REMOVE)
        ? quint32(msg.wParam) : 0;
}
}

class NativeInputTests : public QObject {
    Q_OBJECT
    HWND normal = nullptr;
    HWND zoomed = nullptr;
    HWND target = nullptr;
    QList<Input> injected;
    NativeInput sink{
        [this](const Input &in) { injected.append(in); return true; },
        [this](int, int) { return reinterpret_cast<quintptr>(target); }
    };
private slots:
    void initTestCase()
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = testWindowProc;
        wc.cbWndExtra = sizeof(LONG_PTR);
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
        injected.clear();
        target = normal;
    }

    void captionCommands()
    {
        for (const auto command : {SC_MINIMIZE, SC_MAXIMIZE, SC_RESTORE}) {
            target = command == SC_RESTORE ? zoomed : normal;
            SetWindowLongPtrW(target, GWLP_USERDATA, command == SC_MINIMIZE ? HTMINBUTTON : HTMAXBUTTON);
            QVERIFY(sink.apply({Input::Down, 1}));
            QCOMPARE(takeCommand(target), 0u);
            QVERIFY(sink.apply({Input::Up, 1}));
            QCOMPARE(takeCommand(target), quint32(command));
            QVERIFY(sink.apply({Input::Up, 1}));
            QCOMPARE(takeCommand(target), 0u);
        }
        QVERIFY(injected.isEmpty());
    }

    void requestedPointIsUsedAtBothEnds()
    {
        QList<QPoint> checked;
        NativeInput probe{[](const Input &) { return false; },
            [&](int x, int y) {
                checked.append(QPoint(x, y));
                return reinterpret_cast<quintptr>(x == 0 ? normal : nullptr);
            }};
        SetWindowLongPtrW(normal, GWLP_USERDATA, HTMINBUTTON);
        QVERIFY(probe.apply({Input::Down, 1, 0, 0}));
        QVERIFY(probe.apply({Input::Up, 1, 65535, 65535}));
        QCOMPARE(checked.size(), 2);
        QCOMPARE(checked.first(), QPoint(0, 0));
        QCOMPARE(checked.last(), QPoint(GetSystemMetrics(SM_CXSCREEN) - 1,
                                        GetSystemMetrics(SM_CYSCREEN) - 1));
        QCOMPARE(takeCommand(normal), 0u);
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
            SetWindowLongPtrW(target, 0, 0);
            SetWindowLongPtrW(target, GWLP_USERDATA, command == SC_MINIMIZE ? HTMINBUTTON : HTMAXBUTTON);
            input.clear();
            viewer.sendInput({Input::Down, 1});
            QTRY_COMPARE(input.size(), 1);
            // Even while pressed, the host must keep processing network traffic.
            acks.clear();
            host.sendFrame("frame");
            QTRY_COMPARE(acks.size(), 1);
            viewer.sendInput({Input::Up, 1});
            QTRY_COMPARE(GetWindowLongPtrW(target, 0), LONG_PTR(command));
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
        QCOMPARE(takeCommand(normal), 0u);
        QCOMPARE(takeCommand(zoomed), 0u);
        QVERIFY(injected.isEmpty());
    }

    void otherFrameActions()
    {
        for (int hit : {HTCLOSE, HTSYSMENU, HTCAPTION, HTLEFT, HTMAXBUTTON}) {
            SetWindowLongPtrW(normal, GWLP_USERDATA, hit);
            for (quint8 button = hit == HTMAXBUTTON ? 2 : 1; button <= 3; ++button) {
                QVERIFY(sink.apply({Input::Down, button}));
                QVERIFY(sink.apply({Input::Up, button}));
            }
        }
        QCOMPARE(takeCommand(normal), 0u);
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
        QCOMPARE(takeCommand(normal), 0u);
    }
};

QTEST_GUILESS_MAIN(NativeInputTests)
#include "nativeinput_tests.moc"
