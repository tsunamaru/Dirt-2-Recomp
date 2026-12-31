// The LAN link between copies of the game: two or three of them in one process, over
// the loopback network. No game or display needed.
//   c++ -std=c++20 -I. tests/xlive/test_lan_link.cpp shims/xlive/lan_link.cpp -o /tmp/test_lan_link
#include "shims/xlive/lan_link.h"

#undef NDEBUG
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <thread>

using namespace lan;

namespace {
constexpr uint16_t kBase = 50110;  // away from a running game
constexpr Kid kSession{0, 1, 2, 3, 4, 5, 6, 7}, kOther{0, 9, 9, 9, 9, 9, 9, 9};

bool eventually(const std::function<bool()>& f, int ms = 4000) {
    for (int i = 0; i < ms / 5; ++i) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return f();
}

struct Received {
    std::string text;
    uint32_t from = 0;
    uint16_t port = 0;
};
Received next(Link& l, int s, uint32_t timeout = 4000) {
    Received r;
    char b[2048];
    if (!l.wait({s}, {}, timeout)) return r;
    const int n = l.receive(s, b, sizeof b, r.from, r.port);
    assert(n >= 0);
    r.text.assign(b, size_t(n));
    return r;
}
int send(Link& l, int s, const std::string& text, uint32_t to, uint16_t port) {
    return l.send(s, text.data(), text.size(), to, port);
}
// Sends until it arrives: a firewall may drop the first packets of a program it does not know.
Received pass(Link& from, int s, const std::string& text, uint32_t to, uint16_t port, Link& l, int at) {
    Received r;
    for (int i = 0; i < 8 && r.text.empty(); ++i) {
        send(from, s, text, to, port);
        r = next(l, at, 500);
    }
    return r;
}
int bound(Link& l, Proto proto, uint16_t port) {
    const int s = l.socket(proto);
    assert(s > 0 && l.bind(s, port) == 0);
    return s;
}

// A client finds a host by broadcast, then both talk inside a session.
void discovery_and_session() {
    Link host(kBase), client(kBase);
    const int h_find = bound(host, Proto::Udp, 1200), c_find = bound(client, Proto::Udp, 1201);
    assert(host.self().port != client.self().port && host.self().id != client.self().id);

    assert(send(client, c_find, "", kBroadcast, 1300) == 0);  // nobody listens there
    Received r = pass(client, c_find, "anyone?", kBroadcast, 1200, host, h_find);
    assert(r.text == "anyone?" && r.port == 1201);
    assert(next(host, h_find, 100).text.empty());  // once, however many network cards there are
    // The answer goes to where the question came from.
    r = pass(host, h_find, "me", r.from, r.port, client, c_find);
    assert(r.text == "me" && r.port == 1200);
    const auto who = client.peer(r.from);
    assert(who && who->addr == host.self() && who->kid == Kid{});

    host.register_key(kSession);
    client.register_key(kSession);
    const int h = bound(host, Proto::Vdp, 1000), c = bound(client, Proto::Vdp, 1000);
    const int same_number = bound(host, Proto::Udp, 1000);  // a separate set of ports
    const uint32_t to_host = client.token(host.self(), kSession);
    assert(to_host && to_host != r.from);  // the same copy, but within the session
    client.connect(to_host);
    assert(eventually([&] { return client.status(to_host) == Status::Connected; }));
    r = pass(client, c, "join", to_host, 1000, host, h);
    assert(r.text == "join" && host.pending(same_number) == -kWouldBlock);
    const auto joiner = host.peer(r.from);
    assert(joiner && joiner->addr == client.self() && joiner->kid == kSession);
    assert(host.token(client.self(), kSession) == r.from);  // one in_addr per peer and session
    for (int i = 0; i < 200; ++i) send(host, h, std::to_string(i), r.from, 1000);
    for (int i = 0; i < 200; ++i) assert(next(client, c).text == std::to_string(i));

    // Without the key nothing gets through.
    host.unregister_key(kSession);
    send(client, c, "late", to_host, 1000);
    assert(next(host, h, 200).text.empty());
}

// The address in an XNADDR leads nowhere: the machine id still finds the peer.
void wrong_address() {
    Link a(kBase), b(kBase);
    assert(a.open() && b.open());
    a.register_key(kSession);
    b.register_key(kSession);
    const int s = bound(b, Proto::Udp, 7);
    Addr wrong = b.self();
    wrong.ip = 0x010200C0;  // 192.0.2.1
    const uint32_t t = a.token(wrong, kSession);
    a.connect(t);
    assert(eventually([&] { return a.status(t) == Status::Connected; }));
    const int from = a.socket(Proto::Udp);
    assert(pass(a, from, "found", t, 7, b, s).text == "found" && a.port(from) >= 0xC000);
    a.forget(t);
    assert(a.status(t) == Status::Lost && !a.peer(t));
}

void streams() {
    Link host(kBase), client(kBase);
    assert(host.open() && client.open());
    host.register_key(kSession);
    client.register_key(kSession);
    const int l = bound(host, Proto::Stream, 1000);
    uint32_t from = 0;
    uint16_t port = 0;
    char b[64];
    assert(host.accept(l, from, port) == -kInvalid && host.listen(l) == 0 && host.accept(l, from, port) == -kWouldBlock);

    const int c = client.socket(Proto::Stream);
    assert(client.write(c, "x", 1) == -kNotConnected);
    const int r = client.connect(c, client.token(host.self(), kSession), 1000);
    assert(r == 0 || r == -kWouldBlock);
    assert(client.wait({}, {c}, 4000) && client.ready(c).writable && !client.ready(c).failed);
    assert(host.wait({l}, {}, 4000));
    const int h = host.accept(l, from, port);
    assert(h > 0 && port == client.port(c) && from == host.token(client.self(), kSession));

    // Whatever the header arrived with is still there to read, in order.
    std::string sent, got;
    for (int i = 0; i < 20000; ++i) sent += std::to_string(i);
    for (size_t done = 0; got.size() < sent.size();) {
        if (done < sent.size()) {
            const int n = client.write(c, sent.data() + done, sent.size() - done);
            assert(n > 0 || n == -kWouldBlock);
            done += size_t(std::max(n, 0));
        }
        assert(host.wait({h}, {}, 4000));
        const int n = host.read(h, b, sizeof b);
        assert(n > 0);
        got.append(b, size_t(n));
    }
    assert(got == sent && host.read(h, b, sizeof b) == -kWouldBlock && !host.ready(h).readable);
    assert(host.write(h, "bye", 3) == 3 && client.wait({c}, {}, 4000) && client.read(c, b, sizeof b) == 3);
    host.close(h);
    assert(client.wait({c}, {}, 4000) && client.read(c, b, sizeof b) == 0);

    // No such session: the stream is closed without reaching the game.
    const int d = client.socket(Proto::Stream);
    client.connect(d, client.token(host.self(), kOther), 1000);
    assert(client.wait({}, {d}, 4000));
    assert(eventually([&] { return host.accept(l, from, port) == -kWouldBlock && client.ready(d).readable; }));
    assert(client.read(d, b, sizeof b) <= 0);
    // Nobody at that port of the computer.
    const int e = client.socket(Proto::Stream);
    client.connect(e, client.token({kLoopback, uint16_t(kBase + 3), {2, 1, 1, 1, 1, 1}}, kSession), 1000);
    assert(client.wait({}, {e}, 8000) && client.ready(e).failed);
}

void nobody_there() {
    Link a(kBase);
    assert(a.open());
    const uint32_t t = a.token({kLoopback, uint16_t(kBase + 3), {2, 1, 1, 1, 1, 1}}, kSession);
    assert(a.status(t) == Status::Idle);
    a.connect(t);
    assert(a.status(t) == Status::Pending);
    std::atomic<int> calls{0};
    QosResult result;
    a.qos_lookup({{{kLoopback, uint16_t(kBase + 3), {2, 1, 1, 1, 1, 1}}, kSession}}, 4, [&](size_t, const QosResult& r) {
        result = r;
        ++calls;
    });
    assert(eventually([&] { return calls == 1; }) && !result.contacted);
}

void quality_of_service() {
    Link host(kBase), client(kBase);
    assert(host.open() && client.open());
    const std::vector<uint8_t> about(500, 0x5A);
    host.register_key(kSession);
    host.qos_listen(kSession, true, &about, 64000);
    std::atomic<int> calls{0};
    QosResult result[2];
    const auto done = [&](size_t i, const QosResult& r) {
        result[i] = r;
        ++calls;
    };
    client.qos_lookup({{host.self(), kSession}, {host.self(), kOther}}, 4, done);
    assert(eventually([&] { return calls == 2; }));
    assert(result[0].contacted && result[0].enabled && result[0].data == about && result[0].received == 4);
    assert(result[0].bits_per_second == 64000 && result[0].rtt_min_ms >= 1 && result[0].rtt_min_ms <= result[0].rtt_median_ms);
    assert(!result[1].contacted);

    host.qos_listen(kSession, false, nullptr, std::nullopt);
    client.qos_lookup({{host.self(), kSession}}, 1, done);
    assert(eventually([&] { return calls == 3; }) && result[0].contacted && !result[0].enabled && result[0].data.empty());
    host.qos_release(kSession);

    const uint32_t cancelled = client.qos_lookup({{host.self(), kSession}}, 1, done);
    client.qos_cancel(cancelled);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    assert(calls == 3);
}

void sockets() {
    Link a(kBase);
    const int s = bound(a, Proto::Udp, 5), t = a.socket(Proto::Udp);
    uint32_t from;
    uint16_t port;
    char b[4];
    assert(a.receive(t, b, sizeof b, from, port) == -kInvalid);  // not bound
    assert(a.bind(t, 5) == -kAddressInUse && a.bind(s, 6) == -kInvalid);
    assert(a.receive(s, b, sizeof b, from, port) == -kWouldBlock && !a.wait({s}, {}, 20));
    send(a, t, "to myself", a.token(a.self(), {}), 5);  // the copy's own address
    assert(a.pending(s) == 9 && a.wait({s}, {}, 0));
    assert(a.receive(s, b, sizeof b, from, port, true) == -kMessageSize && a.pending(s) == 9);  // cut short, kept
    assert(a.receive(s, b, sizeof b, from, port) == -kMessageSize && a.pending(s) == -kWouldBlock);
    assert(std::memcmp(b, "to m", 4) == 0 && from == kLoopback && port == a.port(t));
    assert(a.close(s) && !a.close(s) && a.send(s, b, 1, kLoopback, 5) == -kNotSocket);

    Link b2(kBase), c(kBase), d(kBase), e(kBase);
    assert(b2.open() && c.open() && d.open() && !e.open() && e.socket(Proto::Udp) == -kNetDown);
}
}  // namespace

int main() {
    discovery_and_session();
    wrong_address();
    streams();
    nobody_there();
    quality_of_service();
    sockets();
    std::cout << "ok\n";
}
