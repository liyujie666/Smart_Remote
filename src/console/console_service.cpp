#include "console_status.h"
#include <sddl.h>
#include <atomic>

namespace {
using namespace sr::console;
namespace status = sr::console::detail;

SERVICE_STATUS_HANDLE serviceStatus{};
HANDLE stopped{}, changed{};
std::atomic<std::uint64_t> notification{};

bool report(DWORD state, DWORD error = NO_ERROR)
{
    SERVICE_STATUS value{};
    value.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    value.dwCurrentState = state;
    value.dwWin32ExitCode = error;
    if (state == SERVICE_RUNNING)
        value.dwControlsAccepted = SERVICE_ACCEPT_SESSIONCHANGE | SERVICE_ACCEPT_STOP
                                  | SERVICE_ACCEPT_SHUTDOWN;
    if (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) {
        value.dwCheckPoint = 1;
        value.dwWaitHint = 5000;
    }
    return SetServiceStatus(serviceStatus, &value) != FALSE;
}

DWORD WINAPI dispatch(DWORD code, DWORD event, void *data, void *)
{
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        SetEvent(stopped);
        return NO_ERROR;
    }
    if (code == SERVICE_CONTROL_INTERROGATE) return NO_ERROR;
    if (code != SERVICE_CONTROL_SESSIONCHANGE) return ERROR_CALL_NOT_IMPLEMENTED;
    auto *session = static_cast<const WTSSESSION_NOTIFICATION *>(data);
    if (!session || session->cbSize < sizeof(*session)) return ERROR_INVALID_DATA;
    switch (event) {
    case WTS_SESSION_LOCK: case WTS_SESSION_UNLOCK:
    case WTS_SESSION_LOGON: case WTS_SESSION_LOGOFF:
    case WTS_CONSOLE_CONNECT: case WTS_CONSOLE_DISCONNECT:
    case WTS_REMOTE_CONNECT: case WTS_REMOTE_DISCONNECT:
        if (session->dwSessionId == WTSGetActiveConsoleSessionId()) {
            notification.store((std::uint64_t(session->dwSessionId) << 32) | event);
            SetEvent(changed);
        }
        break;
    }
    return NO_ERROR;
}

void publish(status::Shared *page)
{
    const ULONGLONG start = GetTickCount64();
    const DWORD id = WTSGetActiveConsoleSessionId();
    const auto observed = status::query(id);
    const auto last = notification.load();
    const State state = status::observedState(id, DWORD(last >> 32), DWORD(last), observed);
    InterlockedIncrement(&page->sequence);
    page->value = {status::Version, GetCurrentProcessId(), start, id, state};
    InterlockedIncrement(&page->sequence);
}

DWORD run()
{
    // No named commands, credentials, network endpoints or child processes.
    // Interactive users have only SECTION_MAP_READ and READ_CONTROL.
    PSECURITY_DESCRIPTOR security = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:LSD:P(A;;0x000f001f;;;LS)(A;;0x00020004;;;IU)", SDDL_REVISION_1,
        &security, nullptr)) return GetLastError();
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security, FALSE};
    const auto objectName = status::name(GetCurrentProcessId());
    SetLastError(NO_ERROR);
    const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE,
                                               0, sizeof(status::Shared), objectName.c_str());
    const DWORD error = GetLastError();
    LocalFree(security);
    if (!mapping) return error;
    if (error == ERROR_ALREADY_EXISTS || !status::ownedByLocalService(mapping)) {
        CloseHandle(mapping);
        return ERROR_ACCESS_DENIED;
    }
    auto *page = static_cast<status::Shared *>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0,
                                                            sizeof(status::Shared)));
    if (!page) {
        const auto result = GetLastError();
        CloseHandle(mapping);
        return result;
    }
    DWORD result = NO_ERROR;
    publish(page);
    if (!report(SERVICE_RUNNING)) result = GetLastError();
    const HANDLE waits[] = {stopped, changed};
    while (!result) {
        const DWORD wait = WaitForMultipleObjects(2, waits, FALSE, 1000);
        if (wait == WAIT_OBJECT_0) break;
        if (wait != WAIT_OBJECT_0 + 1 && wait != WAIT_TIMEOUT) {
            result = GetLastError();
            break;
        }
        publish(page);
    }
    report(SERVICE_STOP_PENDING);
    InterlockedIncrement(&page->sequence);
    UnmapViewOfFile(page);
    CloseHandle(mapping);
    return result;
}

void WINAPI serviceMain(DWORD, LPWSTR *)
{
    serviceStatus = RegisterServiceCtrlHandlerExW(ServiceName, dispatch, nullptr);
    if (!serviceStatus) return;
    report(SERVICE_START_PENDING);
    stopped = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const DWORD result = stopped && changed ? run() : ERROR_NOT_ENOUGH_MEMORY;
    if (changed) CloseHandle(changed);
    if (stopped) CloseHandle(stopped);
    report(SERVICE_STOPPED, result);
}

int selfTest()
{
    // Deliberately offline: no SCM interaction and no system lock events.
    status::Shared page{2, {status::Version, 9, 100, 4, State::Locked}};
    status::Snapshot value{};
    if (!status::load(&page, value)) return 1;
    if (status::validate(value, 9, 200, 4, 4) != State::Locked) return 2;
    if (status::validate(value, 9, 200, 5, 4) != State::Disconnected) return 3;
    if (status::validate(value, 9, 5000, 4, 4) != State::Unavailable) return 4;
    if (status::combine(State::Locked, State::Unlocked) != State::Locked) return 5;
    if (status::observedState(4, 4, WTS_SESSION_LOCK, State::Unlocked) != State::Locked) return 6;
    return 0;
}
}

int main(int argc, char **argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--self-test")) return selfTest();
    if (argc != 1) return ERROR_INVALID_PARAMETER;
    wchar_t name[] = L"SmartRemoteConsole";
    SERVICE_TABLE_ENTRYW table[] = {{name, serviceMain}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : int(GetLastError());
}
