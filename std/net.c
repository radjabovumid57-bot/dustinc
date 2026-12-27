/* -std=c99 hides the POSIX networking functions without this. */
#ifndef _WIN32
#define _DEFAULT_SOURCE
#endif

#include "net.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET handle_type;
#define CLOSE closesocket
#define SEND_FLAGS 0

static bool start(void) {
    static long ready = 0;
    WSADATA data;
    if (ready) return true;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false; /* calls are counted */
    ready = 1;
    return true;
}
#else
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int handle_type;
#define INVALID_SOCKET (-1)
#define CLOSE close
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif

static bool start(void) { return true; }
#endif

int64_t net_listen(int32_t port, bool everyone) {
    struct sockaddr_in address;
    handle_type s;
    if (port < 0 || port > 65535 || !start()) return -1;
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return -1;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(everyone ? INADDR_ANY : INADDR_LOOPBACK);
    address.sin_port = htons((unsigned short)port);
    if (bind(s, (struct sockaddr*)&address, sizeof address) != 0 || listen(s, 64) != 0) {
        CLOSE(s);
        return -1;
    }
    return (int64_t)s;
}

/* Which port a listener got; useful after asking for port 0. */
int32_t net_port(int64_t listener) {
    struct sockaddr_in address;
#ifdef _WIN32
    int size = sizeof address;
#else
    socklen_t size = sizeof address;
#endif
    if (getsockname((handle_type)listener, (struct sockaddr*)&address, &size) != 0) return -1;
    return ntohs(address.sin_port);
}

int64_t net_accept(int64_t listener) {
    const handle_type s = accept((handle_type)listener, NULL, NULL);
    return s == INVALID_SOCKET ? -1 : (int64_t)s;
}

bool net_ready(int64_t handle, int32_t milliseconds) {
    fd_set waiting;
    struct timeval limit;
    if (handle < 0) return false;
#ifndef _WIN32
    if (handle >= FD_SETSIZE) return false;
#endif
    FD_ZERO(&waiting);
    FD_SET((handle_type)handle, &waiting);
    limit.tv_sec = milliseconds / 1000;
    limit.tv_usec = milliseconds % 1000 * 1000;
    return select((int)handle + 1, &waiting, NULL, NULL, milliseconds < 0 ? NULL : &limit) > 0;
}

static void set_blocking(handle_type s, bool blocking) {
#ifdef _WIN32
    u_long mode = blocking ? 0 : 1;
    ioctlsocket(s, FIONBIO, &mode);
#else
    const int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, blocking ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
#endif
}

/* Connects, giving up after `milliseconds` unless that is negative. */
static bool reach(handle_type s, const struct sockaddr* to, int size, int32_t milliseconds) {
    fd_set writable, failed;
    struct timeval limit;
    bool done;
    if (milliseconds < 0) return connect(s, to, size) == 0;
    set_blocking(s, false);
    done = connect(s, to, size) == 0;
    if (!done) {
        FD_ZERO(&writable);
        FD_SET(s, &writable);
        failed = writable;
        limit.tv_sec = milliseconds / 1000;
        limit.tv_usec = milliseconds % 1000 * 1000;
        if (select((int)s + 1, NULL, &writable, &failed, &limit) > 0 && FD_ISSET(s, &writable)) {
            int error = 0;
#ifdef _WIN32
            int length = sizeof error;
#else
            socklen_t length = sizeof error;
#endif
            done = getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&error, &length) == 0 && !error;
        }
    }
    set_blocking(s, true);
    return done;
}

int64_t net_connect(const char* host, int32_t port) { return net_connect_within(host, port, -1); }

int64_t net_connect_within(const char* host, int32_t port, int32_t milliseconds) {
    struct addrinfo wanted, *found = NULL, *at;
    char service[16];
    handle_type s = INVALID_SOCKET;
    if (port < 1 || port > 65535 || !start()) return -1;
    memset(&wanted, 0, sizeof wanted);
    wanted.ai_family = AF_INET;
    wanted.ai_socktype = SOCK_STREAM;
    snprintf(service, sizeof service, "%d", (int)port);
    if (getaddrinfo(host, service, &wanted, &found) != 0) return -1;
    for (at = found; at; at = at->ai_next) {
        s = socket(at->ai_family, at->ai_socktype, at->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        if (reach(s, at->ai_addr, (int)at->ai_addrlen, milliseconds)) break;
        CLOSE(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(found);
    return s == INVALID_SOCKET ? -1 : (int64_t)s;
}

void net_close(int64_t handle) {
    if (handle >= 0) CLOSE((handle_type)handle);
}

int32_t net_receive_bytes(int64_t handle, char* buffer, int32_t capacity) {
    return (int32_t)recv((handle_type)handle, buffer, capacity, 0);
}

bool net_send_bytes(int64_t handle, const char* data, uint64_t length) {
    while (length > 0) {
        const int part = length > 65536 ? 65536 : (int)length;
        const int sent = (int)send((handle_type)handle, data, part, SEND_FLAGS);
        if (sent <= 0) return false;
        data += sent;
        length -= (uint64_t)sent;
    }
    return true;
}

static int64_t peer_of(const struct sockaddr_in* a) {
    return (int64_t)ntohl(a->sin_addr.s_addr) << 16 | ntohs(a->sin_port);
}

static handle_type datagrams(void) {
    handle_type s;
    if (!start()) return INVALID_SOCKET;
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#ifdef _WIN32
    if (s != INVALID_SOCKET) {
        /* Otherwise a datagram nobody took makes the next receive fail. */
        BOOL report = FALSE;
        DWORD done = 0;
        WSAIoctl(s, 0x9800000Cu /* SIO_UDP_CONNRESET */, &report, sizeof report, NULL, 0, &done,
                 NULL, NULL);
    }
#endif
    return s;
}

static int64_t bound(int32_t port, uint32_t address) {
    struct sockaddr_in a;
    const handle_type s = datagrams();
    if (s == INVALID_SOCKET) return -1;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(address);
    a.sin_port = htons((unsigned short)port);
    if (bind(s, (struct sockaddr*)&a, sizeof a) != 0) {
        CLOSE(s);
        return -1;
    }
    return (int64_t)s;
}

int64_t net_udp(int32_t port, bool everyone) {
    if (port < 0 || port > 65535) return -1;
    return bound(port, everyone ? INADDR_ANY : INADDR_LOOPBACK);
}

/* For the side that speaks first: any free port, any network. */
int64_t net_udp_client(void) { return bound(0, INADDR_ANY); }

int64_t net_peer(const char* host, int32_t port) {
    struct addrinfo wanted, *found = NULL;
    int64_t peer = -1;
    if (port < 1 || port > 65535 || !start()) return -1;
    memset(&wanted, 0, sizeof wanted);
    wanted.ai_family = AF_INET;
    wanted.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, NULL, &wanted, &found) != 0) return -1;
    if (found) {
        struct sockaddr_in a;
        memcpy(&a, found->ai_addr, sizeof a);
        a.sin_port = htons((unsigned short)port);
        peer = peer_of(&a);
    }
    freeaddrinfo(found);
    return peer;
}

/* Who sent the datagram that is waiting, which stays there. Waits for one. */
int64_t net_sender(int64_t handle) {
    struct sockaddr_in a;
    char first;
#ifdef _WIN32
    int size = sizeof a;
#else
    socklen_t size = sizeof a;
#endif
    memset(&a, 0, sizeof a);
    if (recvfrom((handle_type)handle, &first, 1, MSG_PEEK, (struct sockaddr*)&a, &size) < 0) {
#ifdef _WIN32
        /* A longer datagram than the one byte asked for is not a failure. */
        if (WSAGetLastError() != WSAEMSGSIZE) return -1;
#else
        return -1;
#endif
    }
    return peer_of(&a);
}

bool net_send_to(int64_t handle, int64_t peer, const char* data, int64_t length) {
    struct sockaddr_in a;
    if (handle < 0 || peer < 0 || length < 0 || length > 4096) return false;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl((uint32_t)(peer >> 16));
    a.sin_port = htons((unsigned short)(peer & 0xFFFF));
    return sendto((handle_type)handle, data, (int)length, SEND_FLAGS, (struct sockaddr*)&a,
                  sizeof a) == (int)length;
}
