#pragma once

#include "lan_stream.h"
#include <chrono>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace sr::lan::net {
using Clock = std::chrono::steady_clock;
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket Invalid = INVALID_SOCKET;
constexpr int SendFlags = 0;
inline int lastError() { return WSAGetLastError(); }
inline bool blocked(int e) { return e == WSAEWOULDBLOCK || e == WSAEINTR || e == WSAEINPROGRESS; }
inline bool permission(int e) { return e == WSAEACCES; }
inline void release(Socket fd) { closesocket(fd); }

inline int ready(Socket fd, int ms, bool writing)
{
    fd_set fds, errors;
    FD_ZERO(&fds);
    FD_SET(fd, &fds);
    errors = fds;
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    return select(0, writing ? nullptr : &fds, writing ? &fds : nullptr, &errors, &tv);
}
#else
using Socket = int;
constexpr Socket Invalid = -1;
constexpr int SendFlags = MSG_NOSIGNAL;
inline int lastError() { return errno; }
inline bool blocked(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR || e == EINPROGRESS; }
inline bool permission(int e) { return e == EACCES || e == EPERM; }
inline void release(Socket fd) { ::close(fd); }

inline int ready(Socket fd, int ms, bool writing)
{
    pollfd p{fd, static_cast<short>(writing ? POLLOUT : POLLIN), 0};
    return poll(&p, 1, ms);
}
#endif
inline Error networkError(int e) { return permission(e) ? Error::Permission : Error::Network; }

struct Deadline {
    Clock::time_point end;
    const std::atomic_bool &cancelled;
    Error check() const
    {
        if (cancelled.load()) return Error::Cancelled;
        return Clock::now() < end ? Error::None : Error::Timeout;
    }
};
}
