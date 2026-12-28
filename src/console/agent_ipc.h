#pragma once

#include <windows.h>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace sr::console {

// Query access only. A failure or a different desktop always stops capture.
inline bool normalDesktop()
{
    const auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;
    wchar_t name[64] = {};
    DWORD length = 0;
    const bool available = GetUserObjectInformationW(input, UOI_NAME, name, sizeof(name), &length)
                           && _wcsicmp(name, L"Default") == 0;
    CloseDesktop(input);
    return available;
}

namespace ipc {
inline bool standardUser()
{
    TOKEN_ELEVATION token{};
    DWORD bytes = 0;
    return GetTokenInformation(GetCurrentProcessToken(), TokenElevation, &token, sizeof(token), &bytes)
        && bytes == sizeof(token) && !token.TokenIsElevated;
}

struct Close { void operator()(HANDLE handle) const { CloseHandle(handle); } };
struct Unmap { void operator()(void *ptr) const { UnmapViewOfFile(ptr); } };
using Handle = std::unique_ptr<void, Close>;

// Local ABI only. Each handle is private to the parent/child pair. The
// request and reply events serialize access to this one-slot buffer.
inline constexpr DWORD Version = 1;
enum class Status : DWORD { Pending, Dxgi, Gdi, Unchanged, Paused, Detached, Failed };
struct Page {
    DWORD version;
    DWORD capacity;
    ULONGLONG instance;
    ULONGLONG boundary;
    DWORD session;
    DWORD sequence;
    DWORD pointer;
    DWORD refresh;
    DWORD completed;
    Status status;
    DWORD width;
    DWORD height;
};
static_assert(sizeof(Page) == 56 && std::is_trivially_copyable_v<Page>);
using View = std::unique_ptr<Page, Unmap>;
inline constexpr DWORD MaxPixels = 64u * 1024 * 1024;

inline DWORD imageBytes(DWORD w, DWORD h)
{
    return w && h && w <= MaxPixels / h ? w * h * 4u : 0u;
}

inline bool validFrame(const Page &page, DWORD capacity, DWORD sequence)
{
    const DWORD bytes = imageBytes(page.width, page.height);
    return page.version == Version && page.capacity == capacity && page.completed == sequence
        && (page.status == Status::Dxgi || page.status == Status::Gdi)
        && bytes && bytes <= capacity;
}
} // namespace ipc
} // namespace sr::console
