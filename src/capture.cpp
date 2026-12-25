#include "capture.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <QScopeGuard>
#include <cstring>

using Microsoft::WRL::ComPtr;

struct DesktopCapture::Impl {
    int width = GetSystemMetrics(SM_CXSCREEN);
    int height = GetSystemMetrics(SM_CYSCREEN);
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    void *pixels = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging;
    bool haveFrame = false;
    bool hardwarePointer = false;
    bool lastIncludePointer = false;
    Backend lastBackend = Backend::Unavailable;

    Impl()
    {
        if (width < 1 || height < 1 || qint64(width) * height > 64 * 1024 * 1024) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height; // top-down BGRA
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        memory = CreateCompatibleDC(nullptr);
        if (!memory) return;
        bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap) return;
        previous = SelectObject(memory, bitmap);
        initDxgi();
    }

    ~Impl()
    {
        if (previous) SelectObject(memory, previous);
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
    }

    void initDxgi()
    {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return;
        const HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        for (UINT i = 0; ; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(i, &adapter))) return;
            for (UINT j = 0; ; ++j) {
                ComPtr<IDXGIOutput> out;
                if (FAILED(adapter->EnumOutputs(j, &out))) break;
                DXGI_OUTPUT_DESC desc{};
                if (FAILED(out->GetDesc(&desc)) || !desc.AttachedToDesktop
                    || desc.Monitor != primary) continue;
                // A rotated duplication surface needs explicit rotation. GDI already
                // provides a correctly oriented image for those displays.
                if (desc.Rotation != DXGI_MODE_ROTATION_IDENTITY) return;
                ComPtr<IDXGIOutput1> out1;
                if (FAILED(out.As(&out1)) ||
                    FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                        &device, nullptr, &context))) return;
                if (FAILED(out1->DuplicateOutput(device.Get(), &duplication))) return;
                D3D11_TEXTURE2D_DESC texture{};
                texture.Width = UINT(width);
                texture.Height = UINT(height);
                texture.MipLevels = 1;
                texture.ArraySize = 1;
                texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                texture.SampleDesc.Count = 1;
                texture.Usage = D3D11_USAGE_STAGING;
                texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(device->CreateTexture2D(&texture, nullptr, &staging)))
                    duplication.Reset();
                return;
            }
        }
    }

    HRESULT duplicate(bool includePointer)
    {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        const HRESULT status = duplication->AcquireNextFrame(haveFrame ? 0 : 35, &info, &resource);
        if (FAILED(status)) return status;
        const auto release = qScopeGuard([&] { duplication->ReleaseFrame(); });
        // A content update need not include a pointer report. Retain the last
        // separate-pointer state. When unknown, assume it may be in the image.
        if (info.LastMouseUpdateTime.QuadPart != 0)
            hardwarePointer = info.PointerPosition.Visible != FALSE;
        if (pointerAction(Backend::Dxgi, includePointer, hardwarePointer) == PointerAction::Recapture)
            return S_FALSE; // Keep duplication alive, use GDI for this frame.

        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture))) return E_FAIL;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (int(desc.Width) != width || int(desc.Height) != height
            || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return E_FAIL;
        context->CopyResource(staging.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return E_FAIL;
        for (int y = 0; y < height; ++y)
            std::memcpy(static_cast<uchar *>(pixels) + y * width * 4,
                        static_cast<const uchar *>(map.pData) + y * map.RowPitch, width * 4);
        context->Unmap(staging.Get(), 0);
        return S_OK;
    }

    bool blit()
    {
        HDC screen = GetDC(nullptr);
        if (!screen) return false;
        const BOOL ok = BitBlt(memory, 0, 0, width, height, screen, 0, 0, SRCCOPY | CAPTUREBLT);
        ReleaseDC(nullptr, screen);
        return ok;
    }

    void pointer()
    {
        CURSORINFO cursor{};
        cursor.cbSize = sizeof(cursor);
        if (!GetCursorInfo(&cursor) || !(cursor.flags & CURSOR_SHOWING)) return;
        ICONINFO icon{};
        if (!GetIconInfo(cursor.hCursor, &icon)) return;
        DrawIconEx(memory, cursor.ptScreenPos.x - int(icon.xHotspot),
                   cursor.ptScreenPos.y - int(icon.yHotspot), cursor.hCursor,
                   0, 0, 0, nullptr, DI_NORMAL);
        if (icon.hbmMask) DeleteObject(icon.hbmMask);
        if (icon.hbmColor) DeleteObject(icon.hbmColor);
    }
};

DesktopCapture::DesktopCapture() : d(std::make_unique<Impl>()) {}
DesktopCapture::~DesktopCapture() = default;

DesktopCapture::Backend DesktopCapture::backend() const
{
    if (!d->previous || !d->pixels) return Backend::Unavailable;
    if (d->haveFrame) return d->lastBackend;
    return d->duplication ? Backend::Dxgi : Backend::Gdi;
}

QImage DesktopCapture::grab(QString &error, bool includePointer, bool refresh)
{
    error.clear();
    if (d->width != GetSystemMetrics(SM_CXSCREEN) || d->height != GetSystemMetrics(SM_CYSCREEN))
        d = std::make_unique<Impl>();
    if (backend() == Backend::Unavailable) {
        error = QStringLiteral("主屏幕不可用，已结束共享。");
        return {};
    }
    Backend source = Backend::Gdi;
    if (d->duplication) {
        const auto status = d->duplicate(includePointer);
        if (status == S_OK) {
            source = Backend::Dxgi;
        } else if (status == DXGI_ERROR_WAIT_TIMEOUT) {
            // A new resolution needs a frame even on an idle desktop.
            if (!refresh && d->haveFrame && includePointer == d->lastIncludePointer) return {};
        } else if (FAILED(status)) {
            d->duplication.Reset();
        }
    }
    if (source == Backend::Gdi && !d->blit()) {
        error = QStringLiteral("无法读取当前桌面，已结束共享。");
        return {};
    }
    if (pointerAction(source, includePointer, d->hardwarePointer) == PointerAction::Overlay)
        d->pointer();
    GdiFlush();
    d->haveFrame = true;
    d->lastIncludePointer = includePointer;
    d->lastBackend = source;
    // Non-owning: the worker encodes synchronously before the next grab.
    return QImage(static_cast<const uchar *>(d->pixels), d->width, d->height,
                  d->width * 4, QImage::Format_RGB32);
}
