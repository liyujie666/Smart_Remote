#include "displaymode.h"
#include <QtTest>
#include <windows.h>
#include <utility>

namespace {
DEVMODEW mode(int width, int height, int hz = 60)
{
    DEVMODEW value{};
    value.dmSize = sizeof(value);
    value.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_POSITION
        | DM_DISPLAYFLAGS | DM_BITSPERPEL | DM_DISPLAYORIENTATION;
    value.dmPelsWidth = width;
    value.dmPelsHeight = height;
    value.dmBitsPerPel = 32;
    value.dmDisplayFrequency = hz;
    return value;
}

// All calls, including those made by the destructor, stay inside this fake.
struct FakeDisplay {
    QString primary = "A";
    DEVMODEW current = mode(2560, 1440, 144);
    QList<DEVMODEW> modes{mode(1920, 1080), mode(1280, 720), mode(1280, 720, 144)};
    QList<quint32> flags;
    QList<QString> devices;
    int rejectHz = 0;
    bool failNextWrite = false, ignoreNextWrite = false;

    DisplayMode::Backend backend()
    {
        return {
            [this] { return primary; },
            [this](const QString &device, quint32 index, DEVMODEW &out) {
                if (index == ENUM_CURRENT_SETTINGS) {
                    out = device == "A" ? current : mode(3840, 2160);
                    return true;
                }
                if (index >= quint32(modes.size())) return false;
                out = modes[index];
                return true;
            },
            [this](const QString &device, DEVMODEW &target, quint32 option) -> LONG {
                flags.append(option);
                devices.append(device);
                if (target.dmFields & DM_POSITION) return DISP_CHANGE_BADPARAM;
                if (option == CDS_TEST)
                    return int(target.dmDisplayFrequency) == rejectHz ? DISP_CHANGE_BADMODE : DISP_CHANGE_SUCCESSFUL;
                if (option != 0) return DISP_CHANGE_BADFLAGS;
                if (std::exchange(failNextWrite, false)) return DISP_CHANGE_RESTART;
                if (!std::exchange(ignoreNextWrite, false)) current = target;
                return DISP_CHANGE_SUCCESSFUL;
            }
        };
    }
};
}

class DisplayModeTests final : public QObject {
    Q_OBJECT
private slots:
    void windowsDriverDryRun()
    {
        if (qEnvironmentVariableIntValue("SR_TEST_DISPLAY_PROBE") != 1)
            QSKIP("Optional read-only Windows display driver test");
        auto native = DisplayMode::windowsBackend();
        const auto screen = native.primary();
        QVERIFY(!screen.isEmpty());
        const auto original = DisplayMode().currentPixels();
        QVERIFY(original.isValid());
        // Only CDS_TEST reaches the real driver. Simulate a rejected write,
        // including during cleanup, so this test cannot change the desktop.
        int accepted = 0, intercepted = 0;
        native.change = [&, test = native.change](const QString &device, DEVMODEW &target, quint32 flags) -> LONG {
            if (flags != CDS_TEST) {
                ++intercepted;
                return DISP_CHANGE_FAILED;
            }
            const auto result = test(device, target, CDS_TEST);
            if (result == DISP_CHANGE_SUCCESSFUL) ++accepted;
            return result;
        };
        DisplayMode display(native);
        QString error;
        QSet<QSize> tried;
        for (quint32 i = 0; !accepted; ++i) {
            DEVMODEW mode{};
            if (!native.read(screen, i, mode)) break;
            QSize size(int(mode.dmPelsWidth), int(mode.dmPelsHeight));
            if (size == original || tried.contains(size)) continue;
            tried.insert(size);
            QVERIFY(!display.apply(size, error));
            if (accepted) qInfo() << "Windows CDS_TEST accepted" << size << "unchanged desktop" << original;
        }
        QCOMPARE(display.currentPixels(), original);
        if (tried.isEmpty()) QSKIP("Only one display mode is available");
        QCOMPARE(accepted, 1);
        QCOMPARE(intercepted, 1);
        QVERIFY(!display.active());
    }

    void noChangeForUnmodifiedOrUnsupportedModes()
    {
        FakeDisplay fake;
        fake.modes[0].dmDisplayOrientation = DMDO_90;
        fake.modes[1].dmBitsPerPel = 16;
        fake.modes[2].dmDisplayFlags = DM_INTERLACED;
        {
            DisplayMode display(fake.backend());
            QString error = "stale";
            QCOMPARE(display.currentPixels(), QSize(2560, 1440));
            QVERIFY(display.apply({2560, 1440}, error));
            QVERIFY(error.isEmpty());
            QVERIFY(!display.apply({1920, 1080}, error));
            QVERIFY(!display.apply({1280, 720}, error));
            QVERIFY(!display.apply({1440, 2560}, error));
            QVERIFY(error.contains("1440"));
            QVERIFY(!display.active());
            QVERIFY(display.restore(error));
            QVERIFY(display.apply({}, error));
            QVERIFY(error.isEmpty());
        }
        QVERIFY(fake.flags.isEmpty());
    }

    void repeatedChangesKeepOriginal()
    {
        FakeDisplay fake;
        DisplayMode display(fake.backend());
        QString error;
        QVERIFY(display.apply({1920, 1080}, error));
        QVERIFY(display.active());
        QCOMPARE(display.currentPixels(), QSize(1920, 1080));
        QCOMPARE(fake.current.dmDisplayFrequency, 60u);
        QVERIFY(display.apply({1920, 1080}, error));
        QVERIFY(display.apply({1280, 720}, error));
        QCOMPARE(display.currentPixels(), QSize(1280, 720));
        QCOMPARE(fake.current.dmDisplayFrequency, 144u);
        QVERIFY(display.apply({}, error));
        QVERIFY(!display.active());
        QCOMPARE(display.currentPixels(), QSize(2560, 1440));
        QCOMPARE(fake.current.dmDisplayFrequency, 144u);
        QVERIFY(display.restore(error));
        QCOMPARE(fake.flags, QList<quint32>({CDS_TEST, 0, CDS_TEST, 0, CDS_TEST, 0}));
    }

    void driverTestsAndDestructorCleanup()
    {
        FakeDisplay fake;
        {
            DisplayMode display(fake.backend());
            QString error;
            fake.rejectHz = 144;
            QVERIFY(display.apply({1280, 720}, error));
            QCOMPARE(fake.current.dmDisplayFrequency, 60u);
            fake.rejectHz = 0;
        }
        QCOMPARE(fake.flags, QList<quint32>({CDS_TEST, CDS_TEST, 0, CDS_TEST, 0}));
        QCOMPARE(fake.current.dmPelsWidth, 2560u);
        QCOMPARE(fake.current.dmDisplayFrequency, 144u);
    }

    void switchFailureRollsBack()
    {
        for (bool silentFailure : {false, true}) {
            FakeDisplay fake;
            DisplayMode display(fake.backend());
            QString error;
            QVERIFY(display.apply({1920, 1080}, error));
            fake.failNextWrite = !silentFailure;
            fake.ignoreNextWrite = silentFailure;
            QVERIFY(!display.apply({1280, 720}, error));
            QVERIFY(!error.isEmpty());
            QVERIFY(!display.active());
            QCOMPARE(display.currentPixels(), QSize(2560, 1440));
            QCOMPARE(fake.current.dmDisplayFrequency, 144u);
        }
    }

    void unsupportedTargetAndFailedRestoreCanRetry()
    {
        FakeDisplay fake;
        DisplayMode display(fake.backend());
        QString error;
        QVERIFY(display.apply({1920, 1080}, error));
        fake.failNextWrite = true;
        QVERIFY(!display.apply({1800, 1200}, error));
        QVERIFY(error.contains("1800") && error.contains("2560"));
        QVERIFY(display.active());
        QCOMPARE(display.currentPixels(), QSize(1920, 1080));
        QVERIFY(display.restore(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(display.currentPixels(), QSize(2560, 1440));
        QVERIFY(!display.active());
    }

    void primaryChangeRestoresOnlyOriginalDevice()
    {
        FakeDisplay fake;
        DisplayMode display(fake.backend());
        QString error;
        QVERIFY(display.apply({1920, 1080}, error));
        fake.primary = "B";
        QCOMPARE(display.currentPixels(), QSize(3840, 2160));
        QVERIFY(!display.apply({1280, 720}, error));
        QVERIFY(!display.active());
        QCOMPARE(fake.current.dmPelsWidth, 2560u);
        QCOMPARE(fake.devices, QStringList({"A", "A", "A", "A"}));
    }
};

QTEST_GUILESS_MAIN(DisplayModeTests)
#include "displaymode_tests.moc"
