// LAN play without Games for Windows Live. GFWL ("XNet") gave each copy of the game an
// address (XNADDR), let copies that hold the same session key (XNKID) talk to each other,
// and carried all of the game's ports over a single UDP port. This does the same with a
// UDP socket of its own, and a TCP one on the same port for the game's streams; there is
// no encryption, which the game does not notice.
//
// Every packet names its sender (a random machine id), so a peer is recognised by that id
// and answered at the address its packets really come from: an XNADDR may name another
// network card of the same computer. A peer that does not answer at the address it gave
// is looked for with a broadcast.
//
// Knows nothing of the guest: xnet.cpp puts it behind the xlive.dll exports.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lan {

using Id = std::array<uint8_t, 6>;
using Kid = std::array<uint8_t, 8>;

struct Addr {            // the part of an XNADDR that is used
    uint32_t ip = 0;     // network byte order
    uint16_t port = 0;   // host byte order: the link's UDP port
    Id id{};             // machine id, in place of the Ethernet address
    bool operator==(const Addr&) const = default;
};

struct Peer {
    Addr addr;
    Kid kid{};
};

enum class Proto : uint8_t { Udp, Vdp, Stream };  // the game's own sockets; the first two are datagrams
enum class Status { Idle, Pending, Connected, Lost };

// Winsock error numbers, which the game compares with.
enum Error : int { kNone = 0, kInvalid = 10022, kWouldBlock = 10035, kNotSocket = 10038, kMessageSize = 10040,
                   kAddressInUse = 10048, kNetDown = 10050, kAborted = 10053, kReset = 10054, kIsConnected = 10056,
                   kNotConnected = 10057, kTimedOut = 10060, kRefused = 10061 };

constexpr uint32_t kBroadcast = 0xFFFFFFFF, kLoopback = 0x0100007F;

struct QosResult {
    bool contacted = false, enabled = false;
    uint16_t sent = 0, received = 0, rtt_min_ms = 0, rtt_median_ms = 0;
    uint32_t bits_per_second = 0;
    std::vector<uint8_t> data;
};

class Link {
public:
    // The link takes the first free port from base_port on; broadcasts reach the whole range,
    // so several copies can run on one computer.
    static constexpr uint16_t kBasePort = 50010, kPorts = 4;
    explicit Link(uint16_t base_port = kBasePort);
    ~Link();
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // Opens the UDP port on first use; false without a network. From then on, and for a minute
    // after the last call, the link announces itself to other copies.
    bool open();
    static bool has_network();   // a network card with an address, other than loopback
    Addr self();

    // Packets for a session are dropped unless its key is registered.
    void register_key(const Kid& kid);
    void unregister_key(const Kid& kid);

    // The in_addr that stands for a peer in the game's own sockaddrs.
    uint32_t token(const Addr& addr, const Kid& kid);
    std::optional<Peer> peer(uint32_t token);
    void forget(uint32_t token);
    void connect(uint32_t token);
    Status status(uint32_t token);

    // Sockets. They never block; negative results are -Error.
    int socket(Proto proto);
    bool close(int s);
    int bind(int s, uint16_t port);  // 0: any free port
    int port(int s);
    int send(int s, const void* data, size_t size, uint32_t to, uint16_t to_port);
    int receive(int s, void* data, size_t capacity, uint32_t& from, uint16_t& from_port, bool peek = false);
    int pending(int s);              // size of the next datagram, or -kWouldBlock

    int listen(int s);
    int accept(int s, uint32_t& from, uint16_t& from_port);  // the new socket
    int connect(int s, uint32_t to, uint16_t to_port);       // -kWouldBlock: in progress, until ready() says writable
    int write(int s, const void* data, size_t size);
    int read(int s, void* data, size_t capacity, bool peek = false);  // 0: closed by the other side

    struct Ready {
        bool readable = false, writable = false, failed = false;  // failed: a connection attempt
    };
    Ready ready(int s);
    // Waits until a socket of the first list is readable, or one of the second is writable or
    // has failed. False on timeout.
    bool wait(const std::vector<int>& reads, const std::vector<int>& writes, uint32_t timeout_ms);

    // Writes all packets and stream data, both ways, to a text file from now on.
    void record(const std::string& file);

    // Quality of service: a host's session answers probes with a block of its own data.
    void qos_listen(const Kid& kid, std::optional<bool> enable, const std::vector<uint8_t>* data,
                    std::optional<uint32_t> bits_per_second);
    void qos_release(const Kid& kid);
    // Calls done(index, result) once per target, from another thread.
    using QosDone = std::function<void(size_t, const QosResult&)>;
    uint32_t qos_lookup(const std::vector<Peer>& targets, uint32_t probes, QosDone done);
    void qos_cancel(uint32_t lookup);  // done is not called after this returns

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace lan
