#include "displaymode.h"
#include <QList>
#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <utility>

namespace {
QString primaryDevice()
{
    for (DWORD i = 0; ; ++i) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(nullptr, i, &device, 0)) return {};
        if ((device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) &&
            (device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP))
            return QString::fromWCharArray(device.DeviceName);
    }
}

bool readMode(const QString &device, quint32 index, DEVMODEW &mode)
{
    mode.dmSize = sizeof(mode);
    // Flags 0 enumerate only modes supported by this monitor in its
    // current orientation. The returned dimensions are physical pixels.
    return EnumDisplaySettingsExW(device.toStdWString().c_str(), index, &mode, 0);
}

LONG changeMode(const QString &device, DEVMODEW &mode, quint32 flags)
{
    return ChangeDisplaySettingsExW(device.toStdWString().c_str(), &mode, nullptr, flags, nullptr);
}

QSize pixels(const DEVMODEW &mode)
{
    return {int(mode.dmPelsWidth), int(mode.dmPelsHeight)};
}

bool compatible(const DEVMODEW &a, const DEVMODEW &b)
{
    const DWORD fields = a.dmFields & b.dmFields;
    return (!(fields & DM_BITSPERPEL) || a.dmBitsPerPel == b.dmBitsPerPel)
        && (!(fields & DM_DISPLAYORIENTATION) || a.dmDisplayOrientation == b.dmDisplayOrientation)
        && (!(fields & DM_DISPLAYFLAGS) || !((a.dmDisplayFlags ^ b.dmDisplayFlags) & DM_INTERLACED));
}

bool sameMode(const DEVMODEW &a, const DEVMODEW &b)
{
    return pixels(a) == pixels(b) && compatible(a, b)
        && (!(a.dmFields & b.dmFields & DM_DISPLAYFREQUENCY) || a.dmDisplayFrequency == b.dmDisplayFrequency);
}

bool change(const DisplayMode::Backend &backend, const QString &device, DEVMODEW mode, bool test)
{
    // Do not move displays, set the primary display or update the registry.
    mode.dmFields &= DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY
        | DM_DISPLAYFLAGS | DM_BITSPERPEL | DM_DISPLAYORIENTATION;
    mode.dmDriverExtra = 0;
    return backend.change(device, mode, test ? CDS_TEST : 0) == DISP_CHANGE_SUCCESSFUL;
}
}

DisplayMode::Backend DisplayMode::windowsBackend() { return {primaryDevice, readMode, changeMode}; }
DisplayMode::DisplayMode() : DisplayMode(windowsBackend()) {}
DisplayMode::DisplayMode(Backend backend) : m_backend(std::move(backend)) {}

DisplayMode::~DisplayMode()
{
    QString ignored;
    restore(ignored);
}

QSize DisplayMode::currentPixels() const
{
    const auto device = m_backend.primary();
    DEVMODEW current{};
    if (device.isEmpty() || !m_backend.read(device, ENUM_CURRENT_SETTINGS, current)) return {};
    return pixels(current);
}

bool DisplayMode::apply(QSize requested, QString &error)
{
    if (requested.isEmpty()) return restore(error);
    error.clear();
    const auto fail = [&](QString reason) {
        QString recovery;
        if (!restore(recovery)) reason += recovery;
        error = reason;
        return false;
    };

    const auto device = m_backend.primary();
    DEVMODEW current{};
    if (device.isEmpty() || !m_backend.read(device, ENUM_CURRENT_SETTINGS, current) || pixels(current).isEmpty())
        return fail(QStringLiteral("无法读取被控端主屏分辨率。"));
    if (active() && m_device != device)
        return fail(QStringLiteral("被控端主屏已更换，请重新选择分辨率。"));
    if (active() && requested == pixels(*m_original)) return restore(error);
    if (pixels(current) == requested) return true;

    QList<DEVMODEW> candidates;
    for (quint32 i = 0; ; ++i) {
        DEVMODEW mode{};
        if (!m_backend.read(device, i, mode)) break;
        if (pixels(mode) == requested && compatible(mode, current)) candidates.append(mode);
    }
    // Prefer the original refresh rate even after a switch to a screen
    // where only a lower rate was available.
    const int hz = int(active() ? m_original->dmDisplayFrequency : current.dmDisplayFrequency);
    std::stable_sort(candidates.begin(), candidates.end(), [hz](const DEVMODEW &a, const DEVMODEW &b) {
        return std::abs(int(a.dmDisplayFrequency) - hz) < std::abs(int(b.dmDisplayFrequency) - hz);
    });
    for (const auto &candidate : std::as_const(candidates)) {
        if (!change(m_backend, device, candidate, true)) continue;
        if (!active()) {
            m_device = device;
            m_original = std::make_unique<DEVMODEW>(current);
        }
        if (!change(m_backend, device, candidate, false) || currentPixels() != requested)
            return fail(QStringLiteral("Windows 未能切换被控端主屏分辨率。"));
        return true;
    }
    return fail(QStringLiteral("被控端主屏不支持 %1 × %2。").arg(requested.width()).arg(requested.height()));
}

bool DisplayMode::restore(QString &error)
{
    error.clear();
    if (!active()) return true;
    // Always address the saved device, even if another screen is now primary.
    // Retain the snapshot on failure so a later cleanup can retry.
    const auto restored = [&] {
        DEVMODEW current{};
        return m_backend.read(m_device, ENUM_CURRENT_SETTINGS, current) && sameMode(current, *m_original);
    };
    if (!restored() && (!change(m_backend, m_device, *m_original, true)
                       || !change(m_backend, m_device, *m_original, false) || !restored())) {
        error = QStringLiteral("无法恢复被控端原分辨率 %1 × %2，请检查显示设置。")
                    .arg(m_original->dmPelsWidth).arg(m_original->dmPelsHeight);
        return false;
    }
    m_original.reset();
    m_device.clear();
    return true;
}
