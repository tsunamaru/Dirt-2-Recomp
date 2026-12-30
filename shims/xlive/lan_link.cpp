#include "lan_link.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#ifndef SIO_UDP_CONNRESET  // missing from MinGW's headers
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#elif !defined(__SWITCH__)
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace lan {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr size_t kHeader = 34, kMaxPayload = 4096, kMaxQosData = 1024;
constexpr size_t kMaxQueued = 512, kMaxPeers = 256, kMaxTrace = 6000;
constexpr auto kHelloEvery = milliseconds(500), kKeepAlive = milliseconds(1000);
constexpr auto kAnnounceEvery = milliseconds(1000), kAnnounceFor = milliseconds(60000);
constexpr auto kConnectTimeout = milliseconds(8000), kLostAfter = milliseconds(10000);
constexpr auto kProbeEvery = milliseconds(50), kProbeWait = milliseconds(700), kQosTimeout = milliseconds(2500);

enum class Type : uint8_t { Udp, Vdp, Hello, HelloReply, Find, QosProbe, QosReply, Stream };

struct Endpoint {
    uint32_t ip = 0;    // network byte order
    uint16_t port = 0;  // host byte order
};

struct Card {  // a network card that is up; both in network byte order
    uint32_t ip = 0, broadcast = 0;
};

// ---- the operating system's sockets ----
#if defined(__SWITCH__)
struct UdpSocket {  // no LAN play on the Switch yet
    bool open(uint16_t) { return false; }
    void close() {}
    int send(Endpoint, const std::vector<uint8_t>&) { return 0; }
    int receive(void*, size_t, Endpoint&) { return -1; }
    bool wait(milliseconds) { return false; }
};
struct TcpSocket {
    bool listen(uint16_t) { return false; }
    bool accept(TcpSocket&, Endpoint&) { return false; }
    int connect(Endpoint) { return -kNetDown; }
    int connected() { return -kNetDown; }
    int write(const void*, size_t) { return -kNetDown; }
    int read(void*, size_t, bool) { return -kNetDown; }
    bool readable() { return false; }
    bool writable() { return false; }
    bool valid() const { return false; }
};
std::vector<Card> network_cards() { return {}; }
uint32_t local_address() { return 0; }
#else
#if defined(_WIN32)
using Native = SOCKET;
constexpr Native kNoSocket = INVALID_SOCKET;
using SockLen = int;
void close_native(Native s) { closesocket(s); }
bool start_network() {
    static const bool ok = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    return ok;
}
#else
using Native = int;
constexpr Native kNoSocket = -1;
using SockLen = socklen_t;
void close_native(Native s) { ::close(s); }
bool start_network() { return true; }
#endif

sockaddr_in to_native(Endpoint e) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(e.port);
    a.sin_addr.s_addr = e.ip;
    return a;
}

void set_nonblocking(Native s) {
#if defined(_WIN32)
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
#endif
}

short poll_native(Native s, short events, milliseconds timeout) {
    pollfd p{};
    p.fd = s;
    p.events = events;
#if defined(_WIN32)
    return WSAPoll(&p, 1, int(timeout.count())) > 0 ? p.revents : short(0);
#else
    return ::poll(&p, 1, int(timeout.count())) > 0 ? p.revents : short(0);
#endif
}

// The system's error as the game knows it.
int last_error() {
#if defined(_WIN32)
    const int e = WSAGetLastError();
    return e == WSAEINPROGRESS || e == WSAEALREADY ? int(kWouldBlock) : e;
#else
    switch (errno) {
        case EAGAIN:
        case EINTR:
        case EALREADY:
        case EINPROGRESS: return kWouldBlock;
        case ECONNRESET:
        case EPIPE: return kReset;
        case ECONNREFUSED: return kRefused;
        case ETIMEDOUT: return kTimedOut;
        case ENOTCONN: return kNotConnected;
        default: return kAborted;
    }
#endif
}

class UdpSocket {
public:
    bool open(uint16_t port) {
        if (!start_network()) return false;
        s_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s_ == kNoSocket) return false;
        const int on = 1, buffer = 512 * 1024;
        setsockopt(s_, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on);
        setsockopt(s_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof buffer);
#if defined(_WIN32)
        BOOL report = FALSE;  // "port unreachable" from one peer must not fail the next receive
        DWORD n = 0;
        WSAIoctl(s_, SIO_UDP_CONNRESET, &report, sizeof report, nullptr, 0, &n, nullptr, nullptr);
#endif
        set_nonblocking(s_);
        const sockaddr_in a = to_native({INADDR_ANY, port});
        if (::bind(s_, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0) return true;
        close();
        return false;
    }
    void close() {
        if (s_ != kNoSocket) close_native(s_);
        s_ = kNoSocket;
    }
    // Returns 0 or the system's error. A lost datagram is the game's to notice, whatever the reason.
    int send(Endpoint to, const std::vector<uint8_t>& packet) {
        const sockaddr_in a = to_native(to);
        const auto n = ::sendto(s_, reinterpret_cast<const char*>(packet.data()), SockLen(packet.size()), 0,
                                reinterpret_cast<const sockaddr*>(&a), sizeof a);
#if defined(_WIN32)
        return n < 0 ? WSAGetLastError() : 0;
#else
        return n < 0 ? errno : 0;
#endif
    }
    int receive(void* data, size_t capacity, Endpoint& from) {
        sockaddr_in a{};
        SockLen len = sizeof a;
        const auto n = ::recvfrom(s_, static_cast<char*>(data), SockLen(capacity), 0, reinterpret_cast<sockaddr*>(&a), &len);
        from = {a.sin_addr.s_addr, ntohs(a.sin_port)};
        return int(n);
    }
    bool wait(milliseconds timeout) { return poll_native(s_, POLLIN, timeout) != 0; }

private:
    Native s_ = kNoSocket;
};

class TcpSocket {
public:
    TcpSocket() = default;
    ~TcpSocket() { close(); }
    TcpSocket(TcpSocket&& o) noexcept : s_(std::exchange(o.s_, kNoSocket)) {}
    TcpSocket& operator=(TcpSocket&& o) noexcept {
        std::swap(s_, o.s_);
        return *this;
    }
    bool valid() const { return s_ != kNoSocket; }

    bool listen(uint16_t port) {
        if (!create()) return false;
#if !defined(_WIN32)  // there it would share the port with another program
        const int on = 1;
        setsockopt(s_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#endif
        const sockaddr_in a = to_native({INADDR_ANY, port});
        if (::bind(s_, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0 && ::listen(s_, 16) == 0) return true;
        close();
        return false;
    }
    bool accept(TcpSocket& out, Endpoint& from) {
        sockaddr_in a{};
        SockLen len = sizeof a;
        const Native s = ::accept(s_, reinterpret_cast<sockaddr*>(&a), &len);
        if (s == kNoSocket) return false;
        out.close();
        out.s_ = s;
        out.prepare();
        from = {a.sin_addr.s_addr, ntohs(a.sin_port)};
        return true;
    }
    int connect(Endpoint to) {
        if (!create()) return -kNetDown;
        const sockaddr_in a = to_native(to);
        return ::connect(s_, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0 ? 0 : -last_error();
    }
    // Whether the connection attempt is over: 0, -kWouldBlock or its error.
    int connected() {
        if (!poll_native(s_, POLLOUT, milliseconds(0))) return -kWouldBlock;
        int error = 0;
        SockLen len = sizeof error;
        getsockopt(s_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len);
        return error ? -kRefused : 0;
    }
    int write(const void* data, size_t size) {
#if defined(MSG_NOSIGNAL)
        constexpr int kFlags = MSG_NOSIGNAL;
#else
        constexpr int kFlags = 0;
#endif
        const auto n = ::send(s_, static_cast<const char*>(data), SockLen(size), kFlags);
        return n < 0 ? -last_error() : int(n);
    }
    int read(void* data, size_t capacity, bool peek) {
        const auto n = ::recv(s_, static_cast<char*>(data), SockLen(capacity), peek ? MSG_PEEK : 0);
        return n < 0 ? -last_error() : int(n);
    }
    bool readable() { return poll_native(s_, POLLIN, milliseconds(0)) != 0; }
    bool writable() { return poll_native(s_, POLLOUT, milliseconds(0)) != 0; }

private:
    bool create() {
        close();
        s_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s_ == kNoSocket) return false;
        prepare();
        return true;
    }
    void prepare() {
        set_nonblocking(s_);
        const int on = 1;
        setsockopt(s_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
#if defined(SO_NOSIGPIPE)
        setsockopt(s_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    }
    void close() {
        if (s_ != kNoSocket) close_native(s_);
        s_ = kNoSocket;
    }

    Native s_ = kNoSocket;
};

// Every address of this computer that has a broadcast address, loopback aside.
std::vector<Card> network_cards() {
    std::vector<Card> out;
#if defined(_WIN32)
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buffer;
    IP_ADAPTER_ADDRESSES* list = nullptr;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && result == ERROR_BUFFER_OVERFLOW; ++i) {
        buffer.resize(size);
        list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        result = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, list, &size);
    }
    if (result != ERROR_SUCCESS) return out;
    for (const auto* a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (const auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            const uint32_t ip = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr;
            const unsigned bits = u->OnLinkPrefixLength;
            if (bits > 0 && bits < 31) out.push_back({ip, ip | htonl(0xFFFFFFFFu >> bits)});
        }
    }
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return out;
    for (const ifaddrs* a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_netmask) continue;
        if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK) || !(a->ifa_flags & IFF_BROADCAST)) continue;
        const uint32_t ip = reinterpret_cast<const sockaddr_in*>(a->ifa_addr)->sin_addr.s_addr;
        out.push_back({ip, ip | ~reinterpret_cast<const sockaddr_in*>(a->ifa_netmask)->sin_addr.s_addr});
    }
    freeifaddrs(list);
#endif
    return out;
}

// This computer's address on the network its default route uses (0: none). Connecting a UDP
// socket only chooses the route: nothing is sent.
uint32_t local_address() {
    if (!start_network()) return 0;
    const Native s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kNoSocket) return 0;
    const sockaddr_in to = to_native({htonl(0xC0000201), 9});  // 192.0.2.1, reserved for documentation
    sockaddr_in a{};
    SockLen len = sizeof a;
    const bool ok = ::connect(s, reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0 &&
                    ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0;
    close_native(s);
    return ok ? a.sin_addr.s_addr : 0;
}
#endif

// ---- packets: "D2LN", version, type, ports, the sender's Addr, session, broadcast number, payload ----
// A stream starts with the same header, its type Stream, and carries plain data after it.
constexpr uint8_t kMagic[5] = {'D', '2', 'L', 'N', 1};

void put16(std::vector<uint8_t>& p, uint16_t v) {
    p.push_back(uint8_t(v));
    p.push_back(uint8_t(v >> 8));
}
void put32(std::vector<uint8_t>& p, uint32_t v) {
    put16(p, uint16_t(v));
    put16(p, uint16_t(v >> 16));
}
uint16_t get16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t get32(const uint8_t* p) { return get16(p) | uint32_t(get16(p + 2)) << 16; }

struct Packet {
    Type type{};
    uint16_t from_port = 0, to_port = 0;
    Addr sender;
    Kid kid{};
    uint32_t broadcast = 0;  // counts the sender's broadcasts, 0 for the rest
    const uint8_t* payload = nullptr;
    size_t size = 0;
};

std::vector<uint8_t> build(Type type, uint16_t from_port, uint16_t to_port, const Addr& sender, const Kid& kid,
                           const uint8_t* payload, size_t size, uint32_t broadcast = 0) {
    std::vector<uint8_t> p(kMagic, kMagic + sizeof kMagic);
    p.reserve(kHeader + size);
    p.push_back(uint8_t(type));
    put16(p, from_port);
    put16(p, to_port);
    uint8_t ip[4];
    std::memcpy(ip, &sender.ip, 4);
    p.insert(p.end(), ip, ip + 4);
    put16(p, sender.port);
    p.insert(p.end(), sender.id.begin(), sender.id.end());
    p.insert(p.end(), kid.begin(), kid.end());
    put32(p, broadcast);
    if (size) p.insert(p.end(), payload, payload + size);
    return p;
}

bool parse(const uint8_t* p, size_t n, Packet& out) {
    if (n < kHeader || std::memcmp(p, kMagic, sizeof kMagic) != 0 || p[5] > uint8_t(Type::Stream)) return false;
    out.type = Type(p[5]);
    out.from_port = get16(p + 6);
    out.to_port = get16(p + 8);
    std::memcpy(&out.sender.ip, p + 10, 4);
    out.sender.port = get16(p + 14);
    std::memcpy(out.sender.id.data(), p + 16, 6);
    std::memcpy(out.kid.data(), p + 22, 8);
    out.broadcast = get32(p + 30);
    out.payload = p + kHeader;
    out.size = n - kHeader;
    return true;
}

Id random_id() {
    std::random_device rd;
    Id id;
    for (auto& b : id) b = uint8_t(rd());
    id[0] = uint8_t((id[0] & 0xFC) | 0x02);  // a valid private Ethernet address, and never all zero
    return id;
}

}  // namespace

struct Link::State {
    explicit State(uint16_t base) : base_port(base) {}

    struct Host {            // another copy of the game
        Addr addr;           // as it names itself
        Endpoint at;         // where its packets come from
        bool seen = false;
        Clock::time_point heard{}, asked{}, hello{};
        bool wanted = false;  // connect() was called: keep in touch
        std::deque<uint32_t> broadcasts;  // the last ones seen: they arrive once per network card
    };
    struct Known {
        uint32_t token = 0;
        Id id{};
        Kid kid{};
        bool from_game = false;  // named by the game rather than by a packet
    };
    struct Datagram {
        uint32_t from = 0;
        uint16_t from_port = 0;
        std::vector<uint8_t> data;
    };
    struct Accepted {
        uint32_t from = 0;
        uint16_t from_port = 0;
        TcpSocket tcp;
    };
    enum class StreamState { None, Listening, Connecting, Connected, Failed };
    struct Sock {
        Proto proto{};
        uint16_t port = 0;  // 0: not bound
        std::deque<Datagram> queue;
        // Streams:
        StreamState state = StreamState::None;
        TcpSocket tcp;
        std::vector<uint8_t> greeting;  // the header, sent once connected
        std::deque<Accepted> accepted;
    };
    struct Caller {  // a stream whose header has not arrived in full
        TcpSocket tcp;
        Clock::time_point since{};
    };
    struct Listener {
        bool enabled = false;
        uint32_t bits_per_second = 0;
        std::vector<uint8_t> data;
    };
    struct Probe {
        Peer to;
        std::vector<Clock::time_point> sent;
        std::set<uint8_t> answered;
        std::vector<uint32_t> rtt_us;
        QosResult result;
        bool done = false;
    };
    // A line of the recording: a packet or stream data, either way.
    struct Trace {
        std::chrono::system_clock::time_point at;
        const char* what = "";
        uint32_t ip = 0;
        uint16_t from_port = 0, to_port = 0;
        int size = 0;  // or -Error
        std::array<uint8_t, 48> head{};
    };
    struct Lookup {
        std::vector<Probe> probes;
        uint32_t wanted = 0;
        Clock::time_point started{};
        QosDone done;
    };

    const uint16_t base_port;
    std::mutex mu;
    std::condition_variable arrived;
    UdpSocket udp;
    TcpSocket tcp;  // all streams arrive at the link's port
    std::vector<Caller> callers;
    uint32_t broadcasts = 0;
    Clock::time_point used{}, announced{};
    bool opened = false, stop = false;
    std::thread thread;
    Addr me{0, 0, random_id()};
    std::vector<Card> cards;
    Clock::time_point interfaces_read{};
    std::map<Id, Host> hosts;
    std::vector<Known> known;
    uint32_t next_token = 1;
    std::set<Kid> keys;
    std::map<int, Sock> socks;
    int next_sock = 0x1000;
    std::map<Kid, Listener> listeners;
    std::map<uint32_t, Lookup> lookups;
    uint32_t next_lookup = 1;
    std::vector<Trace> trace;  // not written yet
    FILE* record = nullptr;
    Clock::time_point recorded{};

    // Everything below is called with mu held.
    void note(const char* what, uint32_t ip, uint16_t from_port, uint16_t to_port, const void* data, int size) {
        Trace t{std::chrono::system_clock::now(), what, ip, from_port, to_port, size, {}};
        if (data && size > 0) std::memcpy(t.head.data(), data, std::min(size_t(size), t.head.size()));
        if (record && trace.size() < kMaxTrace) trace.push_back(t);
    }
    void write_trace() {
        if (!record || trace.empty()) return;
        for (const auto& t : trace) {
            const auto ms = std::chrono::duration_cast<milliseconds>(t.at.time_since_epoch()).count();
            std::fprintf(record, "%lld.%03d %-14s %08x %5u %5u %5d ", (long long)(ms / 1000), int(ms % 1000), t.what, t.ip, t.from_port, t.to_port, t.size);
            for (int i = 0; i < std::min(t.size, int(t.head.size())); ++i) std::fprintf(record, "%02x", t.head[size_t(i)]);
            std::fputc('\n', record);
        }
        trace.clear();
        std::fflush(record);
    }

    void read_interfaces(Clock::time_point now) {
        if (interfaces_read != Clock::time_point{} && now - interfaces_read < milliseconds(3000)) return;
        interfaces_read = now;
        cards = network_cards();
        const uint32_t ip = local_address();
        me.ip = ip ? ip : kLoopback;
    }

    // A copy on this computer is reached over loopback: a firewall may stop what goes to its other addresses.
    Endpoint reach(Endpoint e) const {
        const bool here = e.ip == me.ip || std::any_of(cards.begin(), cards.end(), [&](const Card& c) { return c.ip == e.ip; });
        return here ? Endpoint{kLoopback, e.port} : e;
    }
    Endpoint reach(const Host& h) const { return reach(h.seen ? h.at : Endpoint{h.addr.ip, h.addr.port}); }

    void send_to(Endpoint to, Type type, const Kid& kid, const uint8_t* payload, size_t size, uint16_t from_port = 0,
                 uint16_t to_port = 0) {
        const Endpoint at = reach(to);
        if (const int e = udp.send(at, build(type, from_port, to_port, me, kid, payload, size)))
            note("> failed", at.ip, from_port, at.port, nullptr, -e);
    }

    void broadcast(Type type, const Kid& kid, const uint8_t* payload, size_t size, uint16_t from_port = 0,
                   uint16_t to_port = 0) {
        read_interfaces(Clock::now());
        if (!++broadcasts) ++broadcasts;
        const auto packet = build(type, from_port, to_port, me, kid, payload, size, broadcasts);
        for (uint16_t i = 0; i < kPorts; ++i) {
            const uint16_t p = uint16_t(base_port + i);
            for (const Card& card : cards) udp.send({card.broadcast, p}, packet);
            if (p != me.port) udp.send({kLoopback, p}, packet);  // other copies on this computer
        }
        // Wi-Fi may hold a broadcast back for seconds, or lose it: the copies known by now get it directly.
        for (const auto& [id, h] : hosts)
            if (h.seen && Clock::now() - h.heard < kLostAfter) udp.send(reach(h), packet);
    }

    void send_to_host(const Host& h, Type type, const Kid& kid, const uint8_t* payload, size_t size,
                      uint16_t from_port = 0, uint16_t to_port = 0) {
        send_to(reach(h), type, kid, payload, size, from_port, to_port);
    }

    void look_for(Host& h, Clock::time_point now) {
        if (now - h.hello < (h.seen ? kKeepAlive : kHelloEvery)) return;
        h.hello = now;
        send_to_host(h, Type::Hello, {}, nullptr, 0);
        if (!h.seen) broadcast(Type::Find, {}, h.addr.id.data(), h.addr.id.size());
    }

    Host& host(const Addr& a) {
        auto [it, added] = hosts.try_emplace(a.id);
        if (added) it->second.addr = a;
        return it->second;
    }

    Known* find(uint32_t token) {
        const auto it = std::find_if(known.begin(), known.end(), [&](const Known& k) { return k.token == token; });
        return it == known.end() ? nullptr : &*it;
    }

    uint32_t token_for(const Addr& a, const Kid& kid, bool from_game) {
        for (auto& k : known)
            if (k.id == a.id && k.kid == kid) {
                k.from_game |= from_game;
                return k.token;
            }
        if (known.size() >= kMaxPeers) {
            const auto old = std::find_if(known.begin(), known.end(), [](const Known& k) { return !k.from_game; });
            if (old == known.end()) return 0;
            known.erase(old);
        }
        host(a);
        // 10.77.x.y: an address of the usual kind that the game only hands back.
        const uint32_t n = next_token++ & 0xFFFF;
        const uint32_t token = 10u | (77u << 8) | ((n >> 8 & 0xFF) << 16) | ((n & 0xFF) << 24);
        known.push_back({token, a.id, kid, from_game});
        return token;
    }

    void deliver(Proto proto, uint16_t port, uint32_t from, uint16_t from_port, const uint8_t* data, size_t size) {
        for (auto& [id, s] : socks) {
            if (s.proto != proto || s.port != port) continue;
            if (s.queue.size() >= kMaxQueued) break;
            s.queue.push_back({from, from_port, {data, data + size}});
            arrived.notify_all();
            return;
        }
        note("not delivered", from, from_port, port, data, int(size));
    }

    void on_packet(const Packet& p, Endpoint from) {
        if (p.sender.id == me.id) return;  // our own broadcast
        const auto now = Clock::now();
        auto known_host = hosts.find(p.sender.id);
        if (known_host == hosts.end()) {
            if (hosts.size() >= kMaxPeers) forget_strangers();
            if (hosts.size() >= kMaxPeers) return;
            known_host = hosts.try_emplace(p.sender.id).first;
            known_host->second.addr = p.sender;
        }
        Host& h = known_host->second;
        if (h.seen && now - h.heard > milliseconds(3000))
            note("peer silent ms", from.ip, 0, 0, nullptr, int(std::chrono::duration_cast<milliseconds>(now - h.heard).count()));
        const Endpoint before = h.seen ? h.at : Endpoint{};
        // Two network cards can lead to the same computer: stay with one while it works.
        if (!h.seen || (from.ip == h.at.ip && from.port == h.at.port) || now - h.heard > milliseconds(2000)) h.at = from;
        h.seen = true;
        h.heard = now;
        if (h.at.ip != before.ip || h.at.port != before.port) note("peer moves to", h.at.ip, before.port, h.at.port, nullptr, 0);
        if (p.broadcast) {
            if (std::find(h.broadcasts.begin(), h.broadcasts.end(), p.broadcast) != h.broadcasts.end()) return;
            h.broadcasts.push_back(p.broadcast);
            if (h.broadcasts.size() > 64) h.broadcasts.pop_front();
        }

        switch (p.type) {
            case Type::Udp:
            case Type::Vdp: {
                note(p.kid != Kid{} && !keys.contains(p.kid) ? "< without key" : p.type == Type::Vdp ? "< vdp" : "< udp", from.ip, p.from_port, p.to_port, p.payload, int(p.size));
                if (p.kid != Kid{} && !keys.contains(p.kid)) return;
                const uint32_t token = token_for(p.sender, p.kid, false);
                if (token) deliver(p.type == Type::Vdp ? Proto::Vdp : Proto::Udp, p.to_port, token, p.from_port, p.payload, p.size);
                return;
            }
            case Type::Hello: send_to(from, Type::HelloReply, {}, nullptr, 0); return;
            case Type::HelloReply:
            case Type::Stream: return;  // the header of a stream, not a datagram
            case Type::Find:
                if (p.size == me.id.size() && std::memcmp(p.payload, me.id.data(), p.size) == 0)
                    send_to(from, Type::HelloReply, {}, nullptr, 0);
                return;
            case Type::QosProbe: {
                const auto l = listeners.find(p.kid);
                if (p.size != 7 || l == listeners.end()) return;
                std::vector<uint8_t> reply(p.payload, p.payload + p.size);
                reply.push_back(l->second.enabled);
                put32(reply, l->second.bits_per_second);
                if (l->second.enabled) reply.insert(reply.end(), l->second.data.begin(), l->second.data.end());
                send_to(from, Type::QosReply, p.kid, reply.data(), reply.size());
                return;
            }
            case Type::QosReply: on_qos_reply(p, now); return;
        }
    }

    // Takes new streams to the listener they ask for.
    void answer_callers() {
        const auto now = Clock::now();
        Caller c;
        for (Endpoint from; callers.size() < 32 && tcp.valid() && tcp.accept(c.tcp, from);) {
            c.since = now;
            callers.push_back(std::move(c));
            c = {};
        }
        std::erase_if(callers, [&](Caller& caller) {
            uint8_t b[kHeader];
            const int n = caller.tcp.read(b, sizeof b, true);
            if (n < int(kHeader)) return n != -kWouldBlock && n <= 0 ? true : now - caller.since > milliseconds(5000);
            Packet p;
            (void)caller.tcp.read(b, sizeof b, false);
            if (!parse(b, sizeof b, p) || p.type != Type::Stream || (p.kid != Kid{} && !keys.contains(p.kid))) return true;
            for (auto& [id, s] : socks) {
                if (s.proto != Proto::Stream || s.state != StreamState::Listening || s.port != p.to_port) continue;
                const uint32_t token = p.sender.id == me.id ? kLoopback : token_for(p.sender, p.kid, false);
                if (token && s.accepted.size() < 32) s.accepted.push_back({token, p.from_port, std::move(caller.tcp)});
                break;
            }
            return true;
        });
    }

    // Follows a connection attempt.
    void progress(Sock& s) {
        if (s.state != StreamState::Connecting) return;
        const int r = s.tcp.connected();
        if (r == -kWouldBlock) return;
        const bool ok = r == 0 && s.tcp.write(s.greeting.data(), s.greeting.size()) == int(s.greeting.size());
        s.state = ok ? StreamState::Connected : StreamState::Failed;
    }

    Ready ready(Sock& s) {
        if (s.proto != Proto::Stream) return {!s.queue.empty(), true, false};
        progress(s);
        switch (s.state) {
            case StreamState::Listening: answer_callers(); return {!s.accepted.empty(), false, false};
            case StreamState::Connected: return {s.tcp.readable(), s.tcp.writable(), false};
            case StreamState::Failed: return {true, false, true};
            default: return {};
        }
    }

    void forget_strangers() {
        std::erase_if(hosts, [&](const auto& h) {
            return !h.second.wanted &&
                   std::none_of(known.begin(), known.end(), [&](const Known& k) { return k.id == h.first && k.from_game; });
        });
        std::erase_if(known, [&](const Known& k) { return !hosts.contains(k.id); });
    }

    void on_qos_reply(const Packet& p, Clock::time_point now) {
        if (p.size < 12) return;
        const auto l = lookups.find(get32(p.payload));
        const size_t target = get16(p.payload + 4), probe = p.payload[6];
        if (l == lookups.end() || target >= l->second.probes.size()) return;
        Probe& t = l->second.probes[target];
        if (t.done || t.to.addr.id != p.sender.id || probe >= t.sent.size() || !t.answered.insert(uint8_t(probe)).second) return;
        t.rtt_us.push_back(uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(now - t.sent[probe]).count()));
        t.result.contacted = true;
        t.result.enabled = p.payload[7] != 0;
        t.result.bits_per_second = get32(p.payload + 8);
        t.result.data.assign(p.payload + 12, p.payload + p.size);
        if (t.answered.size() >= l->second.wanted) finish(l->second, target);
    }

    void finish(Lookup& l, size_t target) {
        Probe& t = l.probes[target];
        t.done = true;
        t.result.sent = uint16_t(t.sent.size());          //-V1029 at most 255, see send_probes()
        t.result.received = uint16_t(t.answered.size());  //-V1029
        if (!t.rtt_us.empty()) {
            std::sort(t.rtt_us.begin(), t.rtt_us.end());
            const auto ms = [](uint32_t us) { return uint16_t(std::min<uint32_t>((us + 999) / 1000, 0xFFFF)); };
            t.result.rtt_min_ms = ms(t.rtt_us.front());
            t.result.rtt_median_ms = ms(t.rtt_us[t.rtt_us.size() / 2]);
        }
        l.done(target, t.result);
    }

    void send_probes(uint32_t id, Lookup& l, Clock::time_point now) {
        for (size_t i = 0; i < l.probes.size(); ++i) {
            Probe& t = l.probes[i];
            if (t.done) continue;
            if (now - l.started > kQosTimeout ||
                (t.sent.size() >= l.wanted && !t.answered.empty() && now - t.sent.back() > kProbeWait)) {
                finish(l, i);
                continue;
            }
            Host& h = host(t.to.addr);
            if (!h.seen) look_for(h, now);
            // Until the first answer the target may still have to be found: keep asking.
            const size_t limit = t.answered.empty() ? 255 : l.wanted;
            if (t.sent.size() >= limit || (!t.sent.empty() && now - t.sent.back() < kProbeEvery)) continue;
            std::vector<uint8_t> ask;
            put32(ask, id);
            put16(ask, uint16_t(i));
            ask.push_back(uint8_t(t.sent.size()));
            t.sent.push_back(now);
            send_to_host(h, Type::QosProbe, t.to.kid, ask.data(), ask.size());
        }
    }

    int bind(Sock& s, uint16_t port);

    // Returns how long the link's thread may sleep.
    milliseconds tick() {
        const auto now = Clock::now();
        bool busy = false;
        // Lets copies know of each other before a game is looked for, while LAN play is in use.
        if (now - announced >= kAnnounceEvery && (!socks.empty() || now - used < kAnnounceFor)) {
            announced = now;
            broadcast(Type::Hello, {}, nullptr, 0);
        }
        for (auto& [id, h] : hosts)
            if (h.wanted) {
                look_for(h, now);
                busy |= !h.seen;
            }
        for (auto& [id, l] : lookups) {
            send_probes(id, l, now);
            busy |= std::any_of(l.probes.begin(), l.probes.end(), [](const Probe& t) { return !t.done; });
        }
        return milliseconds(busy ? 10 : 100);
    }

    void run() {
        std::vector<uint8_t> buffer(kHeader + kMaxPayload + 1);
        milliseconds sleep(0);
        for (;;) {
            const bool ready = udp.wait(sleep);
            std::lock_guard lk(mu);
            if (stop) return;
            for (int i = 0; ready && i < 64; ++i) {
                Endpoint from;
                const int n = udp.receive(buffer.data(), buffer.size(), from);
                if (n < 0) break;
                Packet p;
                if (size_t(n) < buffer.size() && parse(buffer.data(), size_t(n), p)) on_packet(p, from);
            }
            sleep = tick();
            if (Clock::now() - recorded > milliseconds(500)) {
                recorded = Clock::now();
                write_trace();
            }
        }
    }
};

Link::Link(uint16_t base_port) : s_(std::make_unique<State>(base_port)) {}

Link::~Link() {
    {
        std::lock_guard lk(s_->mu);
        s_->stop = true;
    }
    if (s_->thread.joinable()) s_->thread.join();
    s_->write_trace();
    if (s_->record) std::fclose(s_->record);
    s_->udp.close();
}

bool Link::open() {
    std::lock_guard lk(s_->mu);
    s_->used = Clock::now();
    if (s_->opened) return true;
    for (uint16_t i = 0; i < kPorts && !s_->me.port; ++i) {
        const uint16_t port = uint16_t(s_->base_port + i);
        if (!s_->udp.open(port)) continue;
        if (s_->tcp.listen(port)) s_->me.port = port;
        else s_->udp.close();
    }
    if (!s_->me.port) return false;
    s_->read_interfaces(Clock::now());
    s_->opened = true;
    s_->thread = std::thread([s = s_.get()] { s->run(); });
    return true;
}

bool Link::has_network() { return !network_cards().empty() || local_address() != 0; }

Addr Link::self() {
    std::lock_guard lk(s_->mu);
    s_->read_interfaces(Clock::now());
    return s_->me;
}

void Link::register_key(const Kid& kid) {
    std::lock_guard lk(s_->mu);
    s_->keys.insert(kid);
}

void Link::unregister_key(const Kid& kid) {
    std::lock_guard lk(s_->mu);
    s_->keys.erase(kid);
    s_->listeners.erase(kid);
    std::erase_if(s_->known, [&](const State::Known& k) { return k.kid == kid; });
}

uint32_t Link::token(const Addr& addr, const Kid& kid) {
    std::lock_guard lk(s_->mu);
    if (addr.id == s_->me.id) return kLoopback;
    return s_->token_for(addr, kid, true);
}

std::optional<Peer> Link::peer(uint32_t token) {
    std::lock_guard lk(s_->mu);
    if (token == kLoopback) return Peer{s_->me, {}};
    const auto* k = s_->find(token);
    if (!k) return std::nullopt;
    const auto h = s_->hosts.find(k->id);
    if (h == s_->hosts.end()) return std::nullopt;
    return Peer{h->second.addr, k->kid};
}

void Link::forget(uint32_t token) {
    std::lock_guard lk(s_->mu);
    const auto* k = s_->find(token);
    if (!k) return;
    const Id id = k->id;
    std::erase_if(s_->known, [&](const State::Known& e) { return e.token == token; });
    if (std::none_of(s_->known.begin(), s_->known.end(), [&](const State::Known& e) { return e.id == id; })) s_->hosts[id].wanted = false;
}

void Link::connect(uint32_t token) {
    std::lock_guard lk(s_->mu);
    const auto* k = s_->find(token);
    if (!k) return;
    auto& h = s_->hosts[k->id];
    const auto now = Clock::now();
    if (!h.wanted) h.asked = now;
    h.wanted = true;
    if (h.seen && now - h.heard > kKeepAlive) h.seen = false;  // may have gone since: ask again
    h.hello = {};
    s_->look_for(h, now);
}

Status Link::status(uint32_t token) {
    std::lock_guard lk(s_->mu);
    if (token == kLoopback) return Status::Connected;
    const auto* k = s_->find(token);
    if (!k) return Status::Lost;
    const auto& h = s_->hosts[k->id];
    const auto now = Clock::now();
    if (h.seen) return !h.wanted || now - h.heard < kLostAfter ? Status::Connected : Status::Lost;
    if (!h.wanted) return Status::Idle;
    return now - h.asked < kConnectTimeout ? Status::Pending : Status::Lost;
}

int Link::socket(Proto proto) {
    if (!open()) return -kNetDown;
    std::lock_guard lk(s_->mu);
    const int id = s_->next_sock++;
    s_->socks[id].proto = proto;
    return id;
}

bool Link::close(int s) {
    std::lock_guard lk(s_->mu);
    s_->arrived.notify_all();
    return s_->socks.erase(s) != 0;
}

int Link::bind(int s, uint16_t port) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    if (it->second.port) return -kInvalid;
    return s_->bind(it->second, port);
}

int Link::State::bind(Sock& s, uint16_t port) {
    const auto taken = [&](uint16_t p) {
        return std::any_of(socks.begin(), socks.end(), [&](const auto& e) { return e.second.port == p && e.second.proto == s.proto; });
    };
    for (uint32_t p = 0xC000; !port && p <= 0xFFFF; ++p)
        if (!taken(uint16_t(p))) port = uint16_t(p);
    if (!port || taken(port)) return -kAddressInUse;
    s.port = port;
    return 0;
}

int Link::port(int s) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    return it == s_->socks.end() ? -kNotSocket : it->second.port;
}

int Link::send(int s, const void* data, size_t size, uint32_t to, uint16_t to_port) {
    if (size > kMaxPayload) return -kMessageSize;
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    if (it->second.proto == Proto::Stream) return -kNotConnected;
    if (!it->second.port)  // sending binds a socket that has no port yet
        if (const int r = s_->bind(it->second, 0); r < 0) return r;
    const auto* bytes = static_cast<const uint8_t*>(data);
    const Proto proto = it->second.proto;
    const uint16_t from_port = it->second.port;
    const Type type = proto == Proto::Vdp ? Type::Vdp : Type::Udp;
    if (to == kBroadcast) {
        s_->broadcast(type, {}, bytes, size, from_port, to_port);
    } else if (to == kLoopback || to == s_->me.ip) {
        s_->deliver(proto, to_port, kLoopback, from_port, bytes, size);
    } else if (const auto* k = s_->find(to)) {
        auto& h = s_->hosts[k->id];
        if (!h.seen) s_->look_for(h, Clock::now());
        s_->note(type == Type::Vdp ? "> vdp" : "> udp", s_->reach(h).ip, from_port, to_port, bytes, int(size));
        s_->send_to_host(h, type, k->kid, bytes, size, from_port, to_port);
    } else {
        s_->note("> to nobody", to, from_port, to_port, bytes, int(size));
    }
    return int(size);
}

int Link::receive(int s, void* data, size_t capacity, uint32_t& from, uint16_t& from_port, bool peek) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    auto& q = it->second.queue;
    if (!it->second.port) return -kInvalid;
    if (q.empty()) return -kWouldBlock;
    const auto& d = q.front();
    const size_t n = std::min(capacity, d.data.size());
    if (n) std::memcpy(data, d.data.data(), n);
    const bool cut = n < d.data.size();
    from = d.from;
    from_port = d.from_port;
    if (!peek) q.pop_front();
    return cut ? -kMessageSize : int(n);
}

int Link::pending(int s) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    return it->second.queue.empty() ? -kWouldBlock : int(it->second.queue.front().data.size());
}

int Link::listen(int s) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    auto& sock = it->second;
    if (sock.proto != Proto::Stream || !sock.port || sock.state > State::StreamState::Listening) return -kInvalid;
    sock.state = State::StreamState::Listening;
    return 0;
}

int Link::accept(int s, uint32_t& from, uint16_t& from_port) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    if (it->second.state != State::StreamState::Listening) return -kInvalid;
    s_->answer_callers();
    auto& waiting = it->second.accepted;
    if (waiting.empty()) return -kWouldBlock;
    const int id = s_->next_sock++;
    auto& sock = s_->socks[id];
    sock.proto = Proto::Stream;
    sock.state = State::StreamState::Connected;
    sock.tcp = std::move(waiting.front().tcp);
    from = waiting.front().from;
    from_port = waiting.front().from_port;
    waiting.pop_front();
    return id;
}

int Link::connect(int s, uint32_t to, uint16_t to_port) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    auto& sock = it->second;
    if (sock.proto != Proto::Stream || sock.state == State::StreamState::Listening) return -kInvalid;
    if (sock.state == State::StreamState::Connected) return -kIsConnected;
    if (sock.state == State::StreamState::Connecting) return -kWouldBlock;
    Endpoint at{kLoopback, s_->me.port};
    Kid kid{};
    if (to != kLoopback && to != s_->me.ip) {
        const auto* k = s_->find(to);
        if (!k) return -kRefused;
        const auto& h = s_->hosts[k->id];
        at = s_->reach(h);
        kid = k->kid;
    }
    if (!sock.port)
        if (const int r = s_->bind(sock, 0); r < 0) return r;
    sock.greeting = build(Type::Stream, sock.port, to_port, s_->me, kid, nullptr, 0);
    const int r = sock.tcp.connect(at);
    if (r != 0 && r != -kWouldBlock) return r;
    sock.state = State::StreamState::Connecting;
    s_->progress(sock);
    return sock.state == State::StreamState::Connected ? 0 : -kWouldBlock;
}

int Link::write(int s, const void* data, size_t size) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    s_->progress(it->second);
    const int n = it->second.state == State::StreamState::Connected ? it->second.tcp.write(data, size) : -kNotConnected;
    if (n != -kWouldBlock) s_->note("> stream", 0, uint16_t(s), uint16_t(size), data, n);
    return n;
}

int Link::read(int s, void* data, size_t capacity, bool peek) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    if (it == s_->socks.end()) return -kNotSocket;
    s_->progress(it->second);
    const int n = it->second.state == State::StreamState::Connected ? it->second.tcp.read(data, capacity, peek) : -kNotConnected;
    if (n != -kWouldBlock) s_->note("< stream", 0, uint16_t(s), 0, data, n);
    return n;
}

Link::Ready Link::ready(int s) {
    std::lock_guard lk(s_->mu);
    const auto it = s_->socks.find(s);
    return it == s_->socks.end() ? Ready{true, true, true} : s_->ready(it->second);
}

bool Link::wait(const std::vector<int>& reads, const std::vector<int>& writes, uint32_t timeout_ms) {
    std::unique_lock lk(s_->mu);
    const auto check = [&](int s, bool write) {
        const auto it = s_->socks.find(s);
        if (it == s_->socks.end()) return true;  // closed meanwhile
        const Ready r = s_->ready(it->second);
        return write ? r.writable || r.failed : r.readable;
    };
    const auto any = [&] {
        return std::any_of(reads.begin(), reads.end(), [&](int s) { return check(s, false); }) ||
               std::any_of(writes.begin(), writes.end(), [&](int s) { return check(s, true); });
    };
    const auto start = Clock::now();
    while (!any()) {
        // Datagrams wake it; streams are looked at again and again.
        auto nap = milliseconds(5);
        if (timeout_ms != 0xFFFFFFFF) {
            const auto left = std::chrono::ceil<milliseconds>(start + milliseconds(timeout_ms) - Clock::now());
            if (left <= milliseconds(0)) return false;
            nap = std::min(nap, left);
        }
        s_->arrived.wait_for(lk, nap);
    }
    return true;
}

void Link::record(const std::string& file) {
    std::lock_guard lk(s_->mu);
    if (!s_->record) s_->record = std::fopen(file.c_str(), "w");
}

void Link::qos_listen(const Kid& kid, std::optional<bool> enable, const std::vector<uint8_t>* data,
                      std::optional<uint32_t> bits_per_second) {
    std::lock_guard lk(s_->mu);
    auto& l = s_->listeners[kid];
    if (enable) l.enabled = *enable;
    if (data) l.data.assign(data->begin(), data->begin() + ptrdiff_t(std::min(data->size(), kMaxQosData)));
    if (bits_per_second) l.bits_per_second = *bits_per_second;
}

void Link::qos_release(const Kid& kid) {
    std::lock_guard lk(s_->mu);
    s_->listeners.erase(kid);
}

uint32_t Link::qos_lookup(const std::vector<Peer>& targets, uint32_t probes, QosDone done) {
    if (!open()) {
        for (size_t i = 0; i < targets.size(); ++i) done(i, {});
        return 0;
    }
    std::lock_guard lk(s_->mu);
    const uint32_t id = s_->next_lookup++;
    auto& l = s_->lookups[id];
    l.wanted = std::clamp<uint32_t>(probes, 1, 32);
    l.started = Clock::now();
    l.done = std::move(done);
    for (const auto& t : targets) l.probes.emplace_back().to = t;
    s_->send_probes(id, l, l.started);
    return id;
}

void Link::qos_cancel(uint32_t lookup) {
    std::lock_guard lk(s_->mu);
    s_->lookups.erase(lookup);
}

}  // namespace lan
