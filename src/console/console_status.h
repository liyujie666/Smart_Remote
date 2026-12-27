#pragma once

#include <windows.h>
#include <winsvc.h>
#include <wtsapi32.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

// This local observation can restrict a desktop grant, never issue one.
// In particular, an Unlocked observation cannot clear a WTS lock received
// by the client or replace its normal-desktop and account checks.
namespace sr::console {
enum class State : DWORD { Absent, Unavailable, Unknown, Locked, Unlocked, Disconnected };
inline constexpr wchar_t ServiceName[] = L"SmartRemoteConsole";

namespace detail {
inline constexpr DWORD NoConsole = 0xffffffffu;
inline constexpr DWORD Version = 1;
inline constexpr ULONGLONG MaxAgeMs = 4000;

struct Snapshot {
    DWORD version;
    DWORD pid;
    ULONGLONG sampled;
    DWORD session;
    State state;
};

// Single writer. Use memory barriers and a sequence number so a client
// never needs a writable view (including for the atomic counter).
struct Shared {
    volatile LONG sequence;
    Snapshot value;
};

inline bool load(const Shared *page, Snapshot &value)
{
    for (int i = 0; i < 4; ++i) {
        const LONG seq = page->sequence;
        if (seq == 0 || (seq & 1)) continue;
        MemoryBarrier();
        value = page->value;
        MemoryBarrier();
        if (seq == page->sequence) return true;
    }
    return false;
}

inline std::wstring name(DWORD pid)
{
    return L"Global\\SmartRemoteConsole.Status.1." + std::to_wstring(pid);
}

inline bool ownedByLocalService(HANDLE object)
{
    alignas(void *) unsigned char descriptor[256]{};
    DWORD length = 0;
    PSID owner = nullptr;
    BOOL defaulted = FALSE;
    return GetKernelObjectSecurity(object, OWNER_SECURITY_INFORMATION, descriptor,
                                   sizeof(descriptor), &length)
        && GetSecurityDescriptorOwner(descriptor, &owner, &defaulted)
        && owner && IsWellKnownSid(owner, WinLocalServiceSid);
}

// The MinGW headers in our Windows 10+ build end at WTSSessionInfo (24).
// Only the fixed prefix of WTSINFOEXW level 1 is needed. The union has
// 8-byte alignment. Never expose the remaining fields (including names).
struct SessionPrefix {
    DWORD level;
    alignas(8) DWORD session;
    DWORD connection;
    LONG flags;
};
static_assert(offsetof(SessionPrefix, flags) == 16);

inline State fromWts(const SessionPrefix &data, DWORD session)
{
    if (data.level != 1 || data.session != session) return State::Unknown;
    if (data.connection != WTSActive) return State::Disconnected;
    if (data.flags == 0) return State::Locked;
    if (data.flags == 1) return State::Unlocked;
    return State::Unknown;
}

inline State query(DWORD session)
{
    if (session == NoConsole) return State::Disconnected;
    constexpr auto infoClass = static_cast<WTS_INFO_CLASS>(25); // WTSSessionInfoEx
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, infoClass,
                                     &buffer, &bytes) || !buffer)
        return State::Unknown;
    SessionPrefix prefix{};
    if (bytes >= sizeof(prefix)) std::memcpy(&prefix, buffer, sizeof(prefix));
    WTSFreeMemory(buffer);
    return fromWts(prefix, session);
}

// Keep a negative session notification latched, even while a WTS query
// is still returning the previous state. Positive events only prompt a query.
inline State observedState(DWORD session, DWORD eventSession, DWORD event, State queried)
{
    if (!session || session == NoConsole) return State::Disconnected;
    if (session != eventSession) return queried;
    switch (event) {
    case WTS_CONSOLE_DISCONNECT:
    case WTS_REMOTE_CONNECT:
    case WTS_REMOTE_DISCONNECT:
    case WTS_SESSION_LOGOFF:
        return State::Disconnected;
    case WTS_SESSION_LOCK:
        return queried == State::Disconnected ? queried : State::Locked;
    default:
        return queried;
    }
}

inline State validate(const Snapshot &value, DWORD pid, ULONGLONG now,
                      DWORD ownSession, DWORD activeSession)
{
    if (value.version != Version || !pid || value.pid != pid || value.sampled > now
        || now - value.sampled > MaxAgeMs || value.state < State::Unknown
        || value.state > State::Disconnected) return State::Unavailable;
    if (!ownSession || activeSession == NoConsole || activeSession != ownSession
        || value.session != ownSession) return State::Disconnected;
    return value.state;
}

inline State combine(State published, State local)
{
    if (published == State::Absent || published == State::Unavailable) return published;
    if (published == State::Disconnected || local == State::Disconnected) return State::Disconnected;
    if (published == State::Locked || local == State::Locked) return State::Locked;
    // LocalService may lack Query Information for another user's session.
    // Only a successful same-session observation can fill that gap.
    return local == State::Unlocked ? State::Unlocked : State::Unknown;
}

inline DWORD runningPid(SC_HANDLE service)
{
    SERVICE_STATUS_PROCESS status{};
    DWORD used = 0;
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<LPBYTE>(&status), sizeof(status), &used)
        || status.dwCurrentState != SERVICE_RUNNING
        || status.dwServiceType != SERVICE_WIN32_OWN_PROCESS) return 0;
    return status.dwProcessId;
}

inline bool readSnapshot(DWORD pid, Snapshot &value)
{
    const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ | READ_CONTROL, FALSE, name(pid).c_str());
    if (!mapping) return false;
    bool ok = false;
    if (ownedByLocalService(mapping)) {
        const auto *page = static_cast<const Shared *>(MapViewOfFile(mapping, FILE_MAP_READ,
                                                                     0, 0, sizeof(Shared)));
        if (page) {
            ok = load(page, value);
            UnmapViewOfFile(page);
        }
    }
    CloseHandle(mapping);
    return ok;
}
} // namespace detail

// Intended for the periodic desktop monitor, never the input or video hot path.
inline State readState()
{
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) return State::Unavailable;
    SC_HANDLE service = OpenServiceW(manager, ServiceName, SERVICE_QUERY_STATUS);
    const DWORD error = GetLastError();
    CloseServiceHandle(manager);
    if (!service) return error == ERROR_SERVICE_DOES_NOT_EXIST ? State::Absent : State::Unavailable;

    const DWORD pid = detail::runningPid(service);
    detail::Snapshot value{};
    DWORD own = 0;
    State result = State::Unavailable;
    if (pid && ProcessIdToSessionId(GetCurrentProcessId(), &own)) {
        if (!own || own != WTSGetActiveConsoleSessionId()) {
            result = State::Disconnected;
        } else {
            // WTS may block across a console switch. Recheck session binding
            // and freshness only after the potentially slow query completes.
            const auto local = detail::query(own);
            if (detail::readSnapshot(pid, value) && pid == detail::runningPid(service)) {
                const auto observed = detail::validate(value, pid, GetTickCount64(), own,
                                                       WTSGetActiveConsoleSessionId());
                result = detail::combine(observed, local);
            }
        }
    }
    CloseServiceHandle(service);
    return result;
}
} // namespace sr::console
