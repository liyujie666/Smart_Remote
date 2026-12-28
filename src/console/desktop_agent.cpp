#include "desktop_agent.h"
#include "agent_ipc.h"
#include <QCoreApplication>
#include <QDir>
#include <QScopeGuard>
#include <vector>

namespace sr::console {
using namespace ipc;

struct DesktopAgent::Impl {
    Binding binding;
    Handle process, stop, request, reply;
    View page;
    DWORD sequence = 0, capacity = 0;
    bool pattern = false;

    explicit Impl(Binding b) : binding(b) {}
    ~Impl() { close(); }

    void close()
    {
        if (process) {
            SetEvent(stop.get());
            // The handle belongs to the exact child created here, never a PID
            // looked up from a network message or a shared object.
            if (WaitForSingleObject(process.get(), 500) == WAIT_TIMEOUT) {
                TerminateProcess(process.get(), ERROR_TIMEOUT);
                WaitForSingleObject(process.get(), 500);
            }
            process.reset();
        }
        page.reset();
        sequence = capacity = 0;
    }

    bool start(DWORD bytes)
    {
        if (!bytes || (!pattern && (!binding.valid() || !standardUser() ||
            binding.session != WTSGetActiveConsoleSessionId() || !normalDesktop()))) return false;

        const auto path = QDir::toNativeSeparators(QCoreApplication::applicationDirPath()
                          + QStringLiteral("/SmartRemoteDesktopAgent.exe")).toStdWString();
        const auto dir = QDir::toNativeSeparators(QCoreApplication::applicationDirPath()).toStdWString();
        const DWORD size = DWORD(sizeof(Page)) + bytes;
        Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size, nullptr));
        if (!mapping) return false;
        page.reset(static_cast<Page *>(MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, size)));
        if (!page) return false;
        capacity = bytes;
        *page = {};
        page->version = Version;
        page->capacity = capacity;
        page->session = binding.session;
        page->instance = binding.instance;
        page->boundary = binding.boundary;
        stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        request.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        reply.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!stop || !request || !reply) return false;

        SIZE_T listBytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &listBytes);
        if (!listBytes) return false;
        std::vector<unsigned char> storage(listBytes);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &listBytes)) return false;
        const auto cleanup = qScopeGuard([&] { DeleteProcThreadAttributeList(startup.lpAttributeList); });

        // Only pass these five handles. The parent handle can only be waited on.
        const HANDLE self = GetCurrentProcess();
        const HANDLE sources[]{mapping.get(), self, stop.get(), request.get(), reply.get()};
        const DWORD rights[]{FILE_MAP_WRITE | FILE_MAP_READ, SYNCHRONIZE, SYNCHRONIZE,
                             SYNCHRONIZE, EVENT_MODIFY_STATE};
        HANDLE handles[5]{};
        const auto release = qScopeGuard([&] { for (auto h : handles) if (h) CloseHandle(h); });
        std::wstring args = L"\"" + path + (pattern ? L"\" --test-pattern" : L"\" --capture");
        for (size_t i = 0; i < std::size(handles); ++i) {
            if (!DuplicateHandle(self, sources[i], self, &handles[i], rights[i], TRUE, 0)) return false;
            args += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(handles[i]));
        }
        args += L" " + std::to_wstring(bytes);
        if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       handles, sizeof(handles), nullptr, nullptr)) return false;
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(path.c_str(), args.data(), nullptr, nullptr, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
                            dir.c_str(), &startup.StartupInfo, &child)) return false;
        CloseHandle(child.hThread);
        process.reset(child.hProcess);
        return true;
    }

    Frame grab(bool pointer, bool refresh)
    {
        const DWORD bytes = pattern ? 16u : imageBytes(GetSystemMetrics(SM_CXSCREEN),
                                                       GetSystemMetrics(SM_CYSCREEN));
        if (bytes != capacity || sequence == MAXDWORD) close();
        if (!process && !start(bytes)) return {};
        page->sequence = ++sequence;
        page->pointer = pointer;
        page->refresh = refresh || sequence == 1;
        page->completed = 0;
        page->status = Status::Pending;
        const HANDLE waits[]{process.get(), reply.get()};
        if (!SetEvent(request.get()) ||
            WaitForMultipleObjects(2, waits, FALSE, sequence == 1 ? 4000 : 1500) != WAIT_OBJECT_0 + 1)
            return {};
        const Page result = *page;
        if (result.version != Version || result.completed != sequence ||
            result.capacity != bytes || result.session != binding.session ||
            result.instance != binding.instance || result.boundary != binding.boundary) return {};
        switch (result.status) {
        case Status::Unchanged: return {Result::Unchanged, {}, {}};
        case Status::Paused: return {Result::Paused, {}, {}};
        case Status::Detached: return {Result::Detached, {}, {}};
        default: break;
        }
        if (!validFrame(result, bytes, sequence)) return {};
        const QImage image(reinterpret_cast<const uchar *>(page.get() + 1),
                           int(result.width), int(result.height), int(result.width * 4),
                           QImage::Format_RGB32);
        if (image.isNull()) return {};
        return {Result::Image, image, result.status == Status::Dxgi ?
                QStringLiteral("Agent / DXGI") : QStringLiteral("Agent / GDI")};
    }
};

DesktopAgent::DesktopAgent(Binding binding) : d(std::make_unique<Impl>(binding)) {}
DesktopAgent::~DesktopAgent() = default;

DesktopAgent::Frame DesktopAgent::grab(bool includePointer, bool refresh)
{
    auto frame = d->grab(includePointer, refresh);
    if (frame.result != Result::Image && frame.result != Result::Unchanged) d->close();
    return frame;
}

bool DesktopAgent::testPattern()
{
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return false;
    DesktopAgent agent({1, 1, session});
    agent.d->pattern = true;
    for (int i = 0; i < 2; ++i) {
        const auto first = agent.grab(false, true);
        if (first.result != Result::Image || first.image.size() != QSize(2, 2)
            || first.image.pixel(0, 0) != 0xff112233 || first.image.pixel(1, 1) != 0xffaabbcc)
            return false;
        if (agent.grab(true, false).result != Result::Unchanged) return false;
        const auto last = agent.grab(true, true);
        if (last.result != Result::Image || last.image.pixel(1, 0) != 0xff445566) return false;
        agent.d->close();
    }
    return true;
}
} // namespace sr::console
