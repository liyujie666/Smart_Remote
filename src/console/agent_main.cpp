#include "agent_ipc.h"
#include "console_status.h"
#include "capture.h"
#include <charconv>
#include <cstring>

namespace {
using namespace sr::console;
using namespace sr::console::ipc;

bool parse(const char *s, uintptr_t &out)
{
    const auto end = s + std::strlen(s);
    const auto result = std::from_chars(s, end, out);
    return result.ec == std::errc{} && result.ptr == end && out;
}

// The IPC slot is tightly packed. A borrowed DXGI mapping can have padding
// on every row, which must never be sent to the parent.
bool copyPixels(void *dst, DWORD capacity, const QImage &image)
{
    const DWORD bytes = imageBytes(image.width(), image.height());
    if (!bytes || bytes > capacity || image.format() != QImage::Format_RGB32 ||
        image.sizeInBytes() < bytes) return false;
    const int row = image.width() * 4;
    if (image.bytesPerLine() < row) return false;
    if (image.bytesPerLine() == row) {
        std::memcpy(dst, image.constBits(), bytes);
    } else {
        for (int y = 0; y < image.height(); ++y)
            std::memcpy(static_cast<uchar *>(dst) + y * row, image.constScanLine(y), row);
    }
    return true;
}

struct LocalDesktop {
    DWORD session;
    ULONGLONG instance, boundary;
    ULONGLONG nextCheck = 0;
    std::unique_ptr<DesktopCapture> source;

    Status check()
    {
        if (session != WTSGetActiveConsoleSessionId()) return Status::Detached;
        if (!normalDesktop()) return Status::Paused;
        // SCM and WTS queries are synchronous. Recheck immediately on startup,
        // then periodically in addition to the two per-grab desktop checks.
        const auto now = GetTickCount64();
        if (now >= nextCheck) {
            const auto current = observeSession(session);
            if (!current.physical || current.instance != instance || current.boundary != boundary)
                return Status::Detached;
            if (current.desktop(false, normalDesktop(), true) != Desktop::Normal)
                return Status::Paused;
            nextCheck = now + 250;
        }
        return Status::Pending;
    }

    Status capture(Page &page, DWORD capacity, bool pointer, bool refresh)
    {
        if (const auto state = check(); state != Status::Pending) return state;
        if (!source) source = std::make_unique<DesktopCapture>(DesktopCapture::Output::BorrowMapped);
        QString error;
        const auto image = source->grab(error, pointer, refresh);
        if (const auto state = check(); state != Status::Pending) return state;
        if (!error.isEmpty()) return Status::Failed;
        if (image.isNull()) return Status::Unchanged;
        if (!copyPixels(&page + 1, capacity, image)) return Status::Failed;
        page.width = image.width();
        page.height = image.height();
        return source->backend() == DesktopCapture::Backend::Dxgi ? Status::Dxgi : Status::Gdi;
    }
};

int run(char **args, bool pattern)
{
    // Handles exist only in the inherited process handle table. Never open
    // a socket, named command channel, foreign process or a different desktop.
    HANDLE handles[5]{};
    for (int i = 0; i < 5; ++i) {
        uintptr_t raw = 0;
        if (!parse(args[i], raw)) return 2;
        handles[i] = reinterpret_cast<HANDLE>(raw);
        if (!SetHandleInformation(handles[i], HANDLE_FLAG_INHERIT, 0)) return 2;
    }
    uintptr_t capacity = 0;
    if (!parse(args[5], capacity) || capacity < 16 || capacity > MaxPixels * 4u) return 2;
    View page(static_cast<Page *>(MapViewOfFile(handles[0], FILE_MAP_WRITE, 0, 0, sizeof(Page) + capacity)));
    if (!page || page->capacity != capacity || page->version != Version) return 3;
    DWORD own = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &own) || own != page->session) return 4;
    LocalDesktop local{own, page->instance, page->boundary, 0, {}};
    if (!pattern && (!standardUser() || !own || !local.instance || !local.boundary)) return 4;
    const HANDLE wait[]{handles[1], handles[2], handles[3]}; // parent, stop, request
    DWORD sequence = 0;
    for (;;) {
        const auto ready = WaitForMultipleObjects(3, wait, FALSE, INFINITE);
        if (ready == WAIT_OBJECT_0 || ready == WAIT_OBJECT_0 + 1) return 0;
        if (ready != WAIT_OBJECT_0 + 2) return 5;
        const Page request = *page;
        if (request.version != Version || request.sequence != ++sequence ||
            request.instance != local.instance || request.boundary != local.boundary ||
            request.session != own || request.capacity != capacity ||
            request.pointer > 1 || request.refresh > 1 || request.status != Status::Pending)
            return 6;
        page->width = page->height = 0;
        Status result;
        if (pattern) {
            // A separate test path that cannot instantiate a capture source.
            page->width = page->height = 2;
            const DWORD pixels[]{0xff112233, 0xff445566, 0xff778899, 0xffaabbcc};
            std::memcpy(page.get() + 1, pixels, sizeof(pixels));
            result = request.refresh ? Status::Gdi : Status::Unchanged;
        } else {
            result = local.capture(*page, DWORD(capacity), request.pointer, request.refresh);
        }
        page->completed = sequence;
        page->status = result;
        if (!SetEvent(handles[4])) return 7;
        // Let the parent retire the child after reading a terminal response.
        if (result == Status::Paused || result == Status::Detached || result == Status::Failed) {
            local.source.reset();
            WaitForMultipleObjects(2, wait, FALSE, 3000);
            return 0;
        }
    }
}
} // namespace

int main(int argc, char **argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--self-test")) {
        const DWORD padded[]{1, 2, 99, 3, 4, 88};
        const DWORD packed[]{1, 2, 3, 4};
        const QImage mapped(reinterpret_cast<const uchar *>(padded), 2, 2, 12, QImage::Format_RGB32);
        const QImage compact(reinterpret_cast<const uchar *>(packed), 2, 2, 8, QImage::Format_RGB32);
        DWORD rejected[4]{};
        if (copyPixels(rejected, sizeof(rejected), {}) ||
            copyPixels(rejected, sizeof(rejected), QImage(2, 2, QImage::Format_ARGB32))) return 1;
        for (const auto &image : {mapped, compact}) {
            DWORD dst[]{0, 0, 0, 0, 77, 66};
            if (copyPixels(dst, sizeof(packed) - 1, image) || dst[0] ||
                !copyPixels(dst, sizeof(packed), image) || std::memcmp(dst, packed, sizeof(packed)) ||
                dst[4] != 77 || dst[5] != 66) return 1;
        }
        Page p{};
        p.version = Version;
        p.status = Status::Gdi;
        p.width = p.height = 2;
        p.capacity = 16;
        p.completed = 1;
        if (!validFrame(p, 16, 1) || validFrame(p, 16, 2) || validFrame(p, 8, 1)) return 1;
        p.width = 0xffffffff;
        return validFrame(p, 16, 1) ? 1 : 0;
    }
    if (argc != 8) return 2;
    const bool pattern = !std::strcmp(argv[1], "--test-pattern");
    if (!pattern && std::strcmp(argv[1], "--capture")) return 2;
    if (!pattern) SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    return run(argv + 2, pattern);
}
