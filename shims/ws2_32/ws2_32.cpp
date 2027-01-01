// Winsock (ordinals). The game only uses these sockets for the online (Quazal) and
// update services, which no longer exist, and for the in-game ads, so the network reports
// itself down. LAN play goes through xlive.dll's (xlive/xnet.cpp).
// Do not connect these to real sockets: the ad module downloads scripts from an address
// that anyone may hold now, and runs them (misc/in_game_ads.cpp keeps it from starting).
// Byte-order helpers and address parsing are real.
#if defined(_WIN32)
#include <cstdio>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

#include <algorithm>

#include "../shim.h"

using namespace shim;

namespace {
constexpr uint32_t SOCKET_ERROR = 0xFFFFFFFF, WSAENETDOWN = 10050;
thread_local uint32_t t_wsa_error = 0;
uint32_t net_down() {
    t_wsa_error = WSAENETDOWN;
    return SOCKET_ERROR;
}
}  // namespace

STDCALL_ORD(ws2_32, 115, 2) {  // WSAStartup(version, *WSADATA)
    if (a[1]) {
        std::memset(rt::host_ptr(a[1]), 0, 400);
        wr16(a[1], 0x0202);
        wr16(a[1] + 2, 0x0202);
        copy_out(a[1] + 4, 257, "WinSock 2.0");
    }
    return 0;
}
STDCALL_ORD(ws2_32, 116, 0) { return 0; }                 // WSACleanup
STDCALL_ORD(ws2_32, 111, 0) { return t_wsa_error; }       // WSAGetLastError
STDCALL_ORD(ws2_32, 112, 1) {                             // WSASetLastError
    t_wsa_error = a[0];
    return 0;
}
STDCALL_ORD(ws2_32, 23, 3) { return net_down(); }         // socket
STDCALL_ORD(ws2_32, 3, 1) { return 0; }                   // closesocket
STDCALL_ORD(ws2_32, 1, 3) { return net_down(); }          // accept
STDCALL_ORD(ws2_32, 2, 3) { return net_down(); }          // bind
STDCALL_ORD(ws2_32, 4, 3) { return net_down(); }          // connect
STDCALL_ORD(ws2_32, 5, 3) { return net_down(); }          // getpeername
STDCALL_ORD(ws2_32, 6, 3) { return net_down(); }          // getsockname
STDCALL_ORD(ws2_32, 7, 5) { return net_down(); }          // getsockopt
STDCALL_ORD(ws2_32, 10, 3) { return net_down(); }         // ioctlsocket
STDCALL_ORD(ws2_32, 13, 2) { return net_down(); }         // listen
STDCALL_ORD(ws2_32, 16, 4) { return net_down(); }         // recv
STDCALL_ORD(ws2_32, 17, 6) { return net_down(); }         // recvfrom
STDCALL_ORD(ws2_32, 18, 5) { return 0; }                  // select: nothing ready
STDCALL_ORD(ws2_32, 19, 4) { return net_down(); }         // send
STDCALL_ORD(ws2_32, 20, 6) { return net_down(); }         // sendto
STDCALL_ORD(ws2_32, 21, 5) { return net_down(); }         // setsockopt
STDCALL_ORD(ws2_32, 22, 2) { return net_down(); }         // shutdown
STDCALL_ORD(ws2_32, 151, 2) {                             // __WSAFDIsSet(s, *fd_set), for xlive's sockets too
    const uint32_t n = std::min<uint32_t>(rd32(a[1]), 64);
    for (uint32_t i = 0; i < n; ++i)
        if (rd32(a[1] + 4 + 4 * i) == a[0]) return 1;
    return 0;
}
STDCALL_ORD(ws2_32, 8, 1) { return __builtin_bswap32(a[0]); }                    // htonl
STDCALL_ORD(ws2_32, 14, 1) { return __builtin_bswap32(a[0]); }                   // ntohl
STDCALL_ORD(ws2_32, 9, 1) { return __builtin_bswap16(uint16_t(a[0])); }          // htons
STDCALL_ORD(ws2_32, 15, 1) { return __builtin_bswap16(uint16_t(a[0])); }         // ntohs
STDCALL_ORD(ws2_32, 11, 1) {                                                      // inet_addr
#if defined(_WIN32)  // winsock2.h defines macros with the names used here
    unsigned b[4];
    char rest;
    if (!a[0] || std::sscanf(a.str(0), "%3u.%3u.%3u.%3u%c", &b[0], &b[1], &b[2], &b[3], &rest) != 4 ||
        b[0] > 255 || b[1] > 255 || b[2] > 255 || b[3] > 255)
        return 0xFFFFFFFF;
    return b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24;
#else
    in_addr x{};
    return inet_pton(AF_INET, a.text(0).c_str(), &x) == 1 ? x.s_addr : 0xFFFFFFFF;
#endif
}
STDCALL_ORD(ws2_32, 12, 1) {  // inet_ntoa (returns a per-thread static buffer)
    static thread_local uint32_t buf = 0;
    if (!buf) buf = rt::heap_alloc(16);
#if defined(_WIN32)
    char s[16];
    std::snprintf(s, sizeof s, "%u.%u.%u.%u", a[0] & 0xFF, a[0] >> 8 & 0xFF, a[0] >> 16 & 0xFF, a[0] >> 24);
#else
    in_addr x{};
    x.s_addr = a[0];
    char s[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &x, s, sizeof s);
#endif
    copy_out(buf, 16, s);
    return buf;
}
STDCALL_ORD(ws2_32, 51, 3) {  // gethostbyaddr
    t_wsa_error = 11001;
    return 0;
}
STDCALL_ORD(ws2_32, 52, 1) {  // gethostbyname
    t_wsa_error = 11001;  // WSAHOST_NOT_FOUND
    return 0;
}
STDCALL_ORD(ws2_32, 57, 2) {  // gethostname
    copy_out(a[0], a[1], "dirt2pc");
    return 0;
}
