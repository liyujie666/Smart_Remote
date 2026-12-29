#include "capture.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <QScopeGuard>
#include <climits>
#include <cstring>

using Microsoft::WRL::ComPtr;

struct DesktopCapture::Impl {
    int width = GetSystemMetrics(SM_CXSCREEN);
    int height = GetSystemMetrics(SM_CYSCREEN);
    HDC memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    void *pixels = nullptr;
    ULONGLONG lastDibUse = 0;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging;
    bool mapped = false;
    bool haveFrame = false;
    bool hardwarePointer = false;
    bool lastIncludePointer = false;
    Backend lastBackend = Backend::Unavailable;

    Impl()
    {
        if (width < 1 || height < 1 || qint64(width) * height > 64 * 1024 * 1024) return;
        initDxgi();
        if (!duplication) {
            releaseDxgi();
            ensureDib();
        }
    }

    ~Impl()
    {
        releaseDxgi();
        releaseDib();
    }

    bool ensureDib()
    {
        lastDibUse = GetTickCount64();
        if (pixels) return true;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height; // top-down BGRA
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        memory = CreateCompatibleDC(nullptr);
        if (!memory) return false;
        bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (bitmap && pixels) previous = SelectObject(memory, bitmap);
        if (previous) return true;
        releaseDib();
        return false;
    }

    void releaseDib()
    {
        if (previous) SelectObject(memory, previous);
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        previous = nullptr;
        bitmap = nullptr;
        memory = nullptr;
        pixels = nullptr;
    }

    void releaseDxgi()
    {
        unmap();
        duplication.Reset();
        staging.Reset();
        context.Reset();
        device.Reset();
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
                if (FAILED(out1->DuplicateOutput(device.Get(), &duplication))) duplication.Reset();
                return;
            }
        }
    }

    HRESULT duplicate(bool includePointer, bool refresh)
    {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        const HRESULT status = duplication->AcquireNextFrame(haveFrame ? 0 : 35, &info, &resource);
        if (FAILED(status)) return status;
        const auto release = qScopeGuard([&] { duplication->ReleaseFrame(); });
        // A content update need not include a pointer report. Retain the last
        // separate-pointer state. When unknown, assume it may be in the image.
        if (info.LastMouseUpdateTime.QuadPart != 0) {
            const bool wasSeparate = hardwarePointer;
            hardwarePointer = info.PointerPosition.Visible != FALSE;
            // In control mode a separate pointer is drawn locally. Only skip
            // a pointer-only update between two known compatible DXGI frames.
            if (!refresh && lastBackend == Backend::Dxgi && !lastIncludePointer && !includePointer
                && wasSeparate && hardwarePointer && !info.LastPresentTime.QuadPart
                && !info.AccumulatedFrames && !info.TotalMetadataBufferSize)
                return DXGI_ERROR_WAIT_TIMEOUT;
        }
        if (pointerAction(Backend::Dxgi, includePointer, hardwarePointer) == PointerAction::Recapture)
            return S_FALSE; // Keep duplication alive, use GDI for this frame.

        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture))) return E_FAIL;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (int(desc.Width) != width || int(desc.Height) != height
            || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return E_FAIL;
        // An embedded pointer can force GDI recapture on every frame.
        // Allocate the readback surface only once DXGI pixels are usable.
        if (!staging) {
            D3D11_TEXTURE2D_DESC target{};
            target.Width = desc.Width;
            target.Height = desc.Height;
            target.MipLevels = 1;
            target.ArraySize = 1;
            target.Format = desc.Format;
            target.SampleDesc.Count = 1;
            target.Usage = D3D11_USAGE_STAGING;
            target.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&target, nullptr, &staging))) return E_FAIL;
        }
        context->CopyResource(staging.Get(), texture.Get());
        // Release the duplicated surface before waiting on our staging copy.
        return S_OK;
    }

    void unmap()
    {
        if (mapped) context->Unmap(staging.Get(), 0);
        mapped = false;
    }

    HRESULT readback(bool direct, QImage &frame)
    {
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return E_FAIL;
        mapped = true;
        if (!map.pData || map.RowPitch < UINT(width * 4) || map.RowPitch > UINT(INT_MAX)) {
            unmap();
            return E_FAIL;
        }
        const auto *data = static_cast<const uchar *>(map.pData);
        if (direct) {
            frame = QImage(data, width, height, map.RowPitch, QImage::Format_RGB32);
            if (!frame.isNull()) return S_OK;
        }
        if (!ensureDib()) {
            unmap();
            return E_OUTOFMEMORY;
        }
        for (int y = 0; y < height; ++y)
            std::memcpy(static_cast<uchar *>(pixels) + y * width * 4,
                        data + size_t(y) * map.RowPitch, width * 4);
        unmap();
        return S_OK;
    }

    bool blit()
    {
        if (!ensureDib()) return false;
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

DesktopCapture::DesktopCapture(Output output)
    : borrowMapped(output == Output::BorrowMapped &&
                   qEnvironmentVariableIntValue("SR_VIDEO_DISABLE_DXGI_DIRECT") != 1),
      d(std::make_unique<Impl>()) {}
DesktopCapture::~DesktopCapture() = default;

DesktopCapture::Backend DesktopCapture::backend() const
{
    if (!d->duplication && !d->pixels) return Backend::Unavailable;
    if (d->haveFrame) return d->lastBackend;
    return d->duplication ? Backend::Dxgi : Backend::Gdi;
}

QImage DesktopCapture::grab(QString &error, bool includePointer, bool refresh)
{
    error.clear();
    d->unmap();
    if (d->width != GetSystemMetrics(SM_CXSCREEN) || d->height != GetSystemMetrics(SM_CYSCREEN)) {
        // Retire the previous duplication before opening the same output.
        d.reset();
        d = std::make_unique<Impl>();
    }
    if (backend() == Backend::Unavailable) {
        error = QStringLiteral("主屏幕不可用，已结束共享。");
        return {};
    }
    Backend source = Backend::Gdi;
    QImage frame;
    if (d->duplication) {
        // Keep the DIB through short runs of alternating pointer modes.
        // Retire it even on an idle desktop once no grab needs it.
        if (d->pixels && GetTickCount64() - d->lastDibUse >= 2000) d->releaseDib();
        auto status = d->duplicate(includePointer, refresh);
        // DrawIconEx writes to the DIB, never to a read-only mapping.
        if (status == S_OK)
            status = d->readback(borrowMapped &&
                pointerAction(Backend::Dxgi, includePointer, d->hardwarePointer) == PointerAction::Keep, frame);
        if (status == S_OK) {
            source = Backend::Dxgi;
        } else if (status == DXGI_ERROR_WAIT_TIMEOUT) {
            // A new resolution needs a frame even on an idle desktop.
            if (!refresh && d->haveFrame && includePointer == d->lastIncludePointer) return {};
        } else if (FAILED(status)) {
            d->releaseDxgi();
        }
    }
    if (source == Backend::Gdi && !d->blit()) {
        error = QStringLiteral("无法读取当前桌面，已结束共享。");
        return {};
    }
    if (pointerAction(source, includePointer, d->hardwarePointer) == PointerAction::Overlay)
        d->pointer();
    if (frame.isNull()) GdiFlush();
    d->haveFrame = true;
    d->lastIncludePointer = includePointer;
    d->lastBackend = source;
    if (!frame.isNull()) return frame;
    return QImage(static_cast<const uchar *>(d->pixels), d->width, d->height,
                  d->width * 4, QImage::Format_RGB32);
}
