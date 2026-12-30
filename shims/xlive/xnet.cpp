// xlive.dll's network half for LAN play: XNet (addresses, session keys, quality of
// service) and the X* socket functions, over lan::Link. Online services stay down.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "live.h"
#include "../vfs.h"

using namespace shim;
using namespace shim::live;

namespace {

constexpr uint32_t SOCKET_ERROR = 0xFFFFFFFF;
constexpr uint32_t WSAEFAULT = 10014, WSAENOBUFS = 10055, WSAHOST_NOT_FOUND = 11001;
constexpr uint32_t kFdSetMax = 64, kPeek = 2;  // FD_SETSIZE, MSG_PEEK

thread_local uint32_t t_error = 0;

uint32_t fail(uint32_t error) {
    t_error = error;
    return SOCKET_ERROR;
}
uint32_t fail(lan::Error error) { return fail(uint32_t(error)); }

// Turns a lan::Link result into a Winsock one.
uint32_t winsock(int result) { return result < 0 ? fail(uint32_t(-result)) : uint32_t(result); }

std::mutex g_mu;
std::set<int> g_nonblocking;                       // sockets with FIONBIO set
std::unordered_map<uint32_t, uint32_t> g_lookups;  // guest XNQOS -> link lookup

bool nonblocking(int s) {
    std::lock_guard lk(g_mu);
    return g_nonblocking.contains(s);
}

// sockaddr_in: family (host order), port (network order), address.
uint16_t sockaddr_port(uint32_t p) { return __builtin_bswap16(rd16(p + 2)); }
void write_sockaddr(uint32_t p, uint32_t p_len, uint32_t ip, uint16_t port) {
    if (!p) return;
    uint8_t a[16] = {2, 0, uint8_t(port >> 8), uint8_t(port)};
    std::memcpy(a + 4, &ip, 4);
    const uint32_t room = p_len ? std::min<uint32_t>(rd32(p_len), sizeof a) : uint32_t(sizeof a);
    std::memcpy(rt::host_ptr(p), a, room);
    if (p_len) wr32(p_len, sizeof a);
}

// Winsock's fd_set: a count, then that many sockets.
std::vector<int> read_fd_set(uint32_t p) {
    std::vector<int> out;
    if (!p) return out;
    const uint32_t n = std::min(rd32(p), kFdSetMax);
    for (uint32_t i = 0; i < n; ++i) out.push_back(int(rd32(p + 4 + 4 * i)));
    return out;
}
void write_fd_set(uint32_t p, const std::vector<int>& s) {
    if (!p) return;
    wr32(p, uint32_t(s.size()));
    for (uint32_t i = 0; i < s.size(); ++i) wr32(p + 4 + 4 * i, uint32_t(s[i]));
}

// The guest's return addresses above a call, to tell why the game made it.
std::string callers(const X86* c) {
    std::string out;
    char b[12];
    for (uint32_t i = 0, n = 0; i < 400 && n < 24; ++i) {
        const uint32_t v = rd32(c->esp + 4 * i);
        if (v < 0x00401010 || v >= 0x012E0000 || (rd8(v - 5) != 0xE8 && rd8(v - 2) != 0xFF && rd8(v - 3) != 0xFF)) continue;
        std::snprintf(b, sizeof b, " %08X", v);
        out += b;
        ++n;
    }
    return out;
}

}  // namespace

// ---- shared with the sessions ----
lan::Link& live::link() {
    static auto* l = [] {
        auto* link = new lan::Link;  // its thread runs until the process ends
        link->record(vfs::data_dir() + "/lan_trace.log");
        return link;
    }();
    return *l;
}

// XNADDR: ina, inaOnline, wPortOnline, abEnet[6], abOnline[20].
lan::Addr live::read_xnaddr(uint32_t p) {
    lan::Addr a;
    a.ip = rd32(p);
    a.port = __builtin_bswap16(rd16(p + 8));
    std::memcpy(a.id.data(), rt::host_ptr(p + 10), a.id.size());
    return a;
}
void live::write_xnaddr(uint32_t p, const lan::Addr& a) {
    std::memset(rt::host_ptr(p), 0, kXnAddrSize);
    wr32(p, a.ip);
    wr32(p + 4, a.ip);
    wr16(p + 8, __builtin_bswap16(a.port));
    std::memcpy(rt::host_ptr(p + 10), a.id.data(), a.id.size());
}
lan::Kid live::read_kid(uint32_t p) {
    lan::Kid k{};
    if (p) std::memcpy(k.data(), rt::host_ptr(p), k.size());
    return k;
}
void live::write_kid(uint32_t p, const lan::Kid& kid) { std::memcpy(rt::host_ptr(p), kid.data(), kid.size()); }

void live::create_key(uint32_t kid_out, uint32_t key_out) {
    std::random_device rd;
    lan::Kid kid;
    for (auto& b : kid) b = uint8_t(rd());
    kid[0] &= 0x0F;  // XNET_XNKID_SYSTEM_LINK
    kid[7] |= 1;     // never the empty id
    write_kid(kid_out, kid);
    for (uint32_t i = 0; i < kKeySize; ++i) wr8(key_out + i, uint8_t(rd()));
}

// ---- XNet ----
STDCALL_ORD(xlive, 51, 1) { return 0; }   // XNetStartup
STDCALL_ORD(xlive, 52, 0) { return 0; }   // XNetCleanup
STDCALL_ORD(xlive, 84, 1) { return 0; }   // XNetSetSystemLinkPort: the link chooses its own
STDCALL_ORD(xlive, 54, 2) {               // XNetCreateKey(*xnkid, *xnkey)
    create_key(a[0], a[1]);
    return 0;
}
STDCALL_ORD(xlive, 55, 2) {               // XNetRegisterKey(xnkid, xnkey)
    link().register_key(read_kid(a[0]));
    return 0;
}
STDCALL_ORD(xlive, 56, 1) {               // XNetUnregisterKey(xnkid)
    rt::log("network: session key let go:%s", callers(c).c_str());
    link().unregister_key(read_kid(a[0]));
    return 0;
}
STDCALL_ORD(xlive, 57, 3) {               // XNetXnAddrToInAddr(xnaddr, xnkid, *in_addr)
    const uint32_t token = link().token(read_xnaddr(a[0]), read_kid(a[1]));
    if (a[2]) wr32(a[2], token);
    return token ? 0 : WSAENOBUFS;
}
STDCALL_ORD(xlive, 58, 3) { return 1; }   // XNetServerToInAddr
STDCALL_ORD(xlive, 60, 3) {               // XNetInAddrToXnAddr(in_addr, *xnaddr, *xnkid)
    const auto peer = link().peer(a[0]);
    if (!peer) return lan::kInvalid;
    if (a[1]) write_xnaddr(a[1], peer->addr);
    if (a[2]) write_kid(a[2], peer->kid);
    return 0;
}
STDCALL_ORD(xlive, 63, 1) {               // XNetUnregisterInAddr(in_addr)
    rt::log("network: peer %08X let go, status %u:%s", a[0], uint32_t(link().status(a[0])), callers(c).c_str());
    link().forget(a[0]);
    return 0;
}
STDCALL_ORD(xlive, 64, 2) {               // XNetXnAddrToMachineId(xnaddr, *id)
    const lan::Id id = read_xnaddr(a[0]).id;
    uint64_t v = 0xFA00;
    for (const uint8_t b : id) v = v << 8 | b;
    wr64(a[1], v);
    return 0;
}
STDCALL_ORD(xlive, 65, 1) {               // XNetConnect(in_addr)
    link().connect(a[0]);
    return 0;
}
STDCALL_ORD(xlive, 66, 1) {               // XNetGetConnectStatus: the same order as lan::Status
    return uint32_t(link().status(a[0]));
}
STDCALL_ORD(xlive, 67, 3) { return WSAHOST_NOT_FOUND; }  // XNetDnsLookup
STDCALL_ORD(xlive, 68, 1) { return 0; }   // XNetDnsRelease
STDCALL_ORD(xlive, 73, 1) {               // XNetGetTitleXnAddr(*xnaddr)
    const bool up = link().open();
    if (a[0]) {
        if (up) write_xnaddr(a[0], link().self());
        else std::memset(rt::host_ptr(a[0]), 0, kXnAddrSize);
    }
    return up ? 0x6A : 1;  // ETHERNET | DHCP | GATEWAY | DNS, or NONE
}
// Asked when the player chooses "Local network", not before. Opening the link here gives it
// the time spent in the menus to meet other copies.
STDCALL_ORD(xlive, 75, 0) {               // XNetGetEthernetLinkStatus
    return lan::Link::has_network() && link().open() ? 0x0B : 0;  // ACTIVE | 100MBPS | FULL_DUPLEX
}

// ---- quality of service ----
STDCALL_ORD(xlive, 69, 5) {  // XNetQosListen(xnkid, data, size, bits per second, flags)
    enum : uint32_t { ENABLE = 1, DISABLE = 2, SET_DATA = 4, SET_BITSPERSEC = 8, RELEASE = 0x10 };
    const lan::Kid kid = read_kid(a[0]);
    const uint32_t flags = a[4];
    if (flags & RELEASE) {
        link().qos_release(kid);
        return 0;
    }
    std::vector<uint8_t> data;
    if ((flags & SET_DATA) && a[1] && a[2]) data.assign(a.ptr<uint8_t>(1), a.ptr<uint8_t>(1) + a[2]);
    link().qos_listen(kid, flags & (ENABLE | DISABLE) ? std::optional(bool(flags & ENABLE)) : std::nullopt,
                      flags & SET_DATA ? &data : nullptr,
                      flags & SET_BITSPERSEC ? std::optional(a[3]) : std::nullopt);
    return 0;
}

// XNQOS: count, pending, then an XNQOSINFO (24 bytes) for each target: flags, reserved,
// probes sent, probes received, data size, data, least and median round trip, bandwidths.
STDCALL_ORD(xlive, 70, 12) {  // XNetQosLookup(cxna, *xnaddrs[], *xnkids[], *xnkeys[], cina, inas[], services[], probes, bits, flags, event, **xnqos)
    constexpr uint32_t kInfo = 24, kData = 1024;
    enum : uint8_t { COMPLETE = 1, TARGET_CONTACTED = 2, TARGET_DISABLED = 4, DATA_RECEIVED = 8 };
    const uint32_t peers = a[0], servers = a[4], event = a[10];
    if (!a[11] || peers + servers > 256) return lan::kInvalid;
    const uint32_t n = peers + servers;
    const uint32_t q = rt::heap_alloc(8 + n * kInfo + peers * kData, true);
    if (!q) return WSAENOBUFS;
    wr32(q, n);
    wr32(q + 4, peers);
    std::vector<lan::Peer> targets;
    for (uint32_t i = 0; i < peers; ++i) targets.push_back({read_xnaddr(rd32(a[1] + 4 * i)), read_kid(rd32(a[2] + 4 * i))});
    for (uint32_t i = peers; i < n; ++i) wr8(q + 8 + i * kInfo, COMPLETE);  // title servers: gone
    wr32(a[11], q);
    if (!peers) {
        if (event) set_event(event);
        return 0;
    }
    const uint32_t id = link().qos_lookup(targets, a[7], [q, n, event](size_t i, const lan::QosResult& r) {
        const uint32_t p = q + 8 + uint32_t(i) * kInfo, d = q + 8 + n * kInfo + uint32_t(i) * kData;
        const auto size = uint16_t(std::min<size_t>(r.data.size(), kData));
        wr16(p + 2, r.sent);
        wr16(p + 4, r.received);
        if (size) {
            std::memcpy(rt::host_ptr(d), r.data.data(), size);
            wr16(p + 6, size);
            wr32(p + 8, d);
        }
        wr16(p + 12, r.rtt_min_ms);
        wr16(p + 14, r.rtt_median_ms);
        constexpr uint32_t kLanBits = 10'000'000;
        wr32(p + 16, r.contacted ? kLanBits : 0);
        wr32(p + 20, r.contacted ? kLanBits : 0);
        uint8_t flags = COMPLETE;
        if (r.contacted) flags |= r.enabled ? TARGET_CONTACTED : TARGET_CONTACTED | TARGET_DISABLED;
        if (size) flags |= DATA_RECEIVED;
        // The game polls the flags: they go last.
        std::atomic_thread_fence(std::memory_order_release);
        wr8(p, flags);
        const uint32_t left = rd32(q + 4) - 1;
        wr32(q + 4, left);
        if (!left && event) set_event(event);
    });
    std::lock_guard lk(g_mu);
    g_lookups[q] = id;
    return 0;
}
STDCALL_ORD(xlive, 72, 1) {  // XNetQosRelease(xnqos)
    uint32_t id = 0;
    {
        std::lock_guard lk(g_mu);
        const auto it = g_lookups.find(a[0]);
        if (it != g_lookups.end()) {
            id = it->second;
            g_lookups.erase(it);
        }
    }
    if (id) link().qos_cancel(id);
    if (a[0]) rt::heap_free(a[0]);
    return 0;
}

// ---- sockets between copies of the game ----
STDCALL_ORD(xlive, 1, 2) { return 0; }                // XWSAStartup
STDCALL_ORD(xlive, 2, 0) { return 0; }                // XWSACleanup
STDCALL_ORD(xlive, 27, 0) { return t_error; }         // XWSAGetLastError
STDCALL_ORD(xlive, 3, 3) {                            // XSocketCreate(af, type, protocol)
    constexpr uint32_t kStream = 1, kDatagram = 2, kVdp = 254;
    if (a[1] == kStream) return winsock(link().socket(lan::Proto::Stream));
    if (a[1] != kDatagram) return fail(lan::kInvalid);
    return winsock(link().socket(a[2] == kVdp ? lan::Proto::Vdp : lan::Proto::Udp));
}
STDCALL_ORD(xlive, 4, 1) {                            // XSocketClose(s)
    const int s = int(a[0]);
    {
        std::lock_guard lk(g_mu);
        g_nonblocking.erase(s);
    }
    rt::log("network: socket %X closed:%s", a[0], callers(c).c_str());
    return link().close(s) ? 0 : fail(lan::kNotSocket);
}
STDCALL_ORD(xlive, 6, 3) {                            // XSocketIOCTLSocket(s, command, *arg)
    constexpr uint32_t kFionbio = 0x8004667E, kFionread = 0x4004667F;
    const int s = int(a[0]);
    if (const int r = link().port(s); r < 0) return winsock(r);
    if (!a[2]) return fail(WSAEFAULT);
    if (a[1] == kFionbio) {
        std::lock_guard lk(g_mu);
        if (rd32(a[2])) g_nonblocking.insert(s);
        else g_nonblocking.erase(s);
        return 0;
    }
    if (a[1] == kFionread) {
        wr32(a[2], uint32_t(std::max(link().pending(s), 0)));
        return 0;
    }
    return fail(lan::kInvalid);
}
STDCALL_ORD(xlive, 7, 5) {                            // XSocketSetSockOpt: nothing to set
    const int r = link().port(int(a[0]));
    return r < 0 ? winsock(r) : 0;
}
STDCALL_ORD(xlive, 9, 3) {                            // XSocketGetSockName(s, *name, *len)
    const int r = link().port(int(a[0]));
    if (r < 0) return winsock(r);
    write_sockaddr(a[1], a[2], 0, uint16_t(r));
    return 0;
}
STDCALL_ORD(xlive, 11, 3) {                           // XSocketBind(s, name, len)
    if (!a[1]) return fail(WSAEFAULT);
    const int r = link().bind(int(a[0]), sockaddr_port(a[1]));
    rt::log("network: socket %X bound to the game's port %u: %d", a[0], sockaddr_port(a[1]), r);
    return winsock(r);
}
STDCALL_ORD(xlive, 12, 3) {                           // XSocketConnect(s, name, len)
    if (!a[1]) return fail(WSAEFAULT);
    const int s = int(a[0]);
    int r = link().connect(s, rd32(a[1] + 4), sockaddr_port(a[1]));
    rt::log("network: stream %X to %08X, port %u: %d", a[0], rd32(a[1] + 4), sockaddr_port(a[1]), r);
    if (r == -lan::kWouldBlock && !nonblocking(s)) {
        link().wait({}, {s}, 0xFFFFFFFF);
        r = link().ready(s).failed ? -lan::kRefused : 0;
    }
    return winsock(r);
}
STDCALL_ORD(xlive, 13, 2) { return winsock(link().listen(int(a[0]))); }  // XSocketListen(s, backlog)
STDCALL_ORD(xlive, 14, 3) {                           // XSocketAccept(s, *name, *len)
    const int s = int(a[0]);
    uint32_t from = 0;
    uint16_t port = 0;
    int r;
    while ((r = link().accept(s, from, port)) == -lan::kWouldBlock && !nonblocking(s)) link().wait({s}, {}, 0xFFFFFFFF);
    if (r < 0) return winsock(r);
    rt::log("network: stream %X from %08X", uint32_t(r), from);
    write_sockaddr(a[1], a[2], from, port);
    if (nonblocking(s)) {  // the new socket is like the one that listens
        std::lock_guard lk(g_mu);
        g_nonblocking.insert(r);
    }
    return uint32_t(r);
}
STDCALL_ORD(xlive, 15, 5) {                           // XSocketSelect(n, *read, *write, *except, timeout)
    std::vector<int> reads = read_fd_set(a[1]), writes = read_fd_set(a[2]), excepts = read_fd_set(a[3]);
    for (const auto* set : {&reads, &writes, &excepts})
        if (std::any_of(set->begin(), set->end(), [](int s) { return link().port(s) < 0; })) return fail(lan::kNotSocket);
    uint32_t wait_ms = 0xFFFFFFFF;
    if (a[4]) wait_ms = uint32_t(std::min<uint64_t>(uint64_t(rd32(a[4])) * 1000 + rd32(a[4] + 4) / 1000, 0xFFFFFFFE));
    link().wait(reads, writes, wait_ms);
    std::erase_if(reads, [](int s) { return !link().ready(s).readable; });
    std::erase_if(writes, [](int s) { return !link().ready(s).writable; });
    std::erase_if(excepts, [](int s) { return !link().ready(s).failed; });
    write_fd_set(a[1], reads);
    write_fd_set(a[2], writes);
    write_fd_set(a[3], excepts);
    return uint32_t(reads.size() + writes.size() + excepts.size());
}
STDCALL_ORD(xlive, 18, 4) {                           // XSocketRecv(s, buf, len, flags)
    const int s = int(a[0]);
    int r;
    while ((r = link().read(s, a.ptr<void>(1), a[2], a[3] & kPeek)) == -lan::kWouldBlock && !nonblocking(s))
        link().wait({s}, {}, 0xFFFFFFFF);
    return winsock(r);
}
STDCALL_ORD(xlive, 22, 4) {                           // XSocketSend(s, buf, len, flags)
    const int s = int(a[0]);
    int r;
    while ((r = link().write(s, a.ptr<void>(1), a[2])) == -lan::kWouldBlock && !nonblocking(s))
        link().wait({}, {s}, 0xFFFFFFFF);
    return winsock(r);
}
STDCALL_ORD(xlive, 20, 6) {                           // XSocketRecvFrom(s, buf, len, flags, *from, *fromlen)
    const int s = int(a[0]);
    uint32_t from = 0;
    uint16_t port = 0;
    int r;
    while ((r = link().receive(s, a.ptr<void>(1), a[2], from, port, a[3] & kPeek)) == -lan::kWouldBlock && !nonblocking(s))
        link().wait({s}, {}, 0xFFFFFFFF);
    if (r >= 0 || r == -lan::kMessageSize) write_sockaddr(a[4], a[5], from, port);
    return winsock(r);
}
STDCALL_ORD(xlive, 24, 6) {                           // XSocketSendTo(s, buf, len, flags, to, tolen)
    if (!a[4]) return fail(WSAEFAULT);
    return winsock(link().send(int(a[0]), a.ptr<void>(1), a[2], rd32(a[4] + 4), sockaddr_port(a[4])));
}
// Overlapped sockets carried the online services.
STDCALL_ORD(xlive, 16, 5) { return 0; }                    // XWSAGetOverlappedResult
STDCALL_ORD(xlive, 21, 9) { return fail(lan::kNetDown); }  // XWSARecvFrom
STDCALL_ORD(xlive, 25, 9) { return fail(lan::kNetDown); }  // XWSASendTo
STDCALL_ORD(xlive, 30, 1) { return 1; }               // XWSACloseEvent
STDCALL_ORD(xlive, 32, 1) { return 1; }               // XWSAResetEvent
STDCALL_ORD(xlive, 33, 5) { return 0x102; }           // XWSAWaitForMultipleEvents: timeout
STDCALL_ORD(xlive, 38, 1) { return uint32_t(__builtin_bswap16(uint16_t(a[0]))); }  // XSocketNTOHS
STDCALL_ORD(xlive, 40, 1) { return uint32_t(__builtin_bswap16(uint16_t(a[0]))); }  // XSocketHTONS
