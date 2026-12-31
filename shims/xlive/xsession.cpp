// xlive.dll's sessions (XSession*) for LAN play. The game finds LAN hosts with a
// broadcast of its own and keeps the list of players itself: a session here is only the
// key its packets travel under, and the record XSessionGetDetails reads back.
#include <algorithm>
#include <mutex>
#include <random>
#include <vector>

#include "live.h"

using namespace shim;
using namespace shim::live;

namespace {

constexpr uint32_t ERROR_FUNCTION_FAILED = 0x65B;
constexpr uint32_t HOST = 1;                                  // XSESSION_CREATE_HOST
constexpr uint32_t kInfoSize = 8 + kXnAddrSize + kKeySize;    // XSESSION_INFO: xnkid, host, key

struct Member {
    uint64_t xuid;
    uint32_t user;  // 0xFE: not on this computer
    bool is_private;
};

struct Session : KObject {
    Session() : KObject(Kind::Other) {}
    ~Session() override { close(); }
    void close() {
        if (open) link().unregister_key(kid);
        open = false;
    }

    std::mutex mu;
    bool open = false;
    uint32_t flags = 0, host_user = 0xFE, public_slots = 0, private_slots = 0, state = 0;
    uint64_t nonce = 0;
    uint8_t info[kInfoSize]{};
    lan::Kid kid{};
    std::vector<Member> members;

    uint32_t used(bool is_private) const {
        return uint32_t(std::count_if(members.begin(), members.end(), [&](const Member& m) { return m.is_private == is_private; }));
    }
    void add(uint64_t xuid, uint32_t user, bool wants_private) {
        remove(xuid);
        members.push_back({xuid, user, wants_private && used(true) < private_slots});
    }
    void remove(uint64_t xuid) {
        std::erase_if(members, [&](const Member& m) { return m.xuid == xuid; });
    }
};

// A new key, with this computer as the host.
void host_session(Session& s, uint32_t info_out) {
    s.close();
    create_key(info_out, info_out + 8 + kXnAddrSize);
    link().open();
    write_xnaddr(info_out + 8, link().self());
    s.host_user = 0;
}
void use_info(Session& s, uint32_t info) {
    std::memcpy(s.info, rt::host_ptr(info), kInfoSize);
    s.kid = read_kid(info);
    link().register_key(s.kid);
    s.open = true;
}

// Runs f on the session with its lock held, then completes the overlapped call.
template <typename F>
uint32_t with_session(uint32_t handle, uint32_t overlapped, F&& f) {
    const auto s = handle_as<Session>(handle);
    if (!s) return ERROR_INVALID_HANDLE;
    uint32_t result;
    {
        std::lock_guard lk(s->mu);
        result = f(*s);
    }
    return complete(overlapped, result);
}

}  // namespace

// XSessionCreate(flags, user, public slots, private slots, *nonce, *info, ov, *handle)
STDCALL_ORD(xlive, 5300, 8) {
    if (!a[5] || !a[7]) return ERROR_INVALID_PARAMETER;
    const auto s = std::make_shared<Session>();
    s->flags = a[0];
    s->public_slots = a[2];
    s->private_slots = a[3];
    if (s->flags & HOST) {
        std::random_device rd;
        s->nonce = uint64_t(rd()) << 32 | rd();
        if (a[4]) wr64(a[4], s->nonce);
        host_session(*s, a[5]);
    } else if (a[4]) {
        s->nonce = rd64(a[4]);
    }
    use_info(*s, a[5]);
    wr32(a[7], handle_new(s));
    rt::log("network: session %02X%02X %s, flags %X, slots %u+%u", s->kid[6], s->kid[7],
            s->flags & HOST ? "hosted" : "joined", s->flags, s->public_slots, s->private_slots);
    return complete(a[6], 0);
}
STDCALL_ORD(xlive, 5330, 2) {  // XSessionDelete(h, ov)
    return with_session(a[0], a[1], [](Session& s) { return s.close(), 0u; });
}
STDCALL_ORD(xlive, 5318, 3) {  // XSessionStart(h, flags, ov)
    return with_session(a[0], a[2], [](Session& s) { return s.state = 2, 0u; });  // XSESSION_STATE_INGAME
}
STDCALL_ORD(xlive, 5332, 2) {  // XSessionEnd(h, ov)
    return with_session(a[0], a[1], [](Session& s) { return s.state = 0, 0u; });  // XSESSION_STATE_LOBBY
}
STDCALL_ORD(xlive, 5322, 5) {  // XSessionModify(h, flags, public slots, private slots, ov)
    return with_session(a[0], a[4], [&](Session& s) {
        s.flags = (s.flags & HOST) | (a[1] & ~HOST);
        s.public_slots = a[2];
        s.private_slots = a[3];
        return 0u;
    });
}
STDCALL_ORD(xlive, 5327, 5) {  // XSessionJoinLocal(h, count, *users, *private, ov)
    return with_session(a[0], a[4], [&](Session& s) {
        for (uint32_t i = 0; i < a[1]; ++i) s.add(local_xuid(), rd32(a[2] + 4 * i), a[3] && rd32(a[3] + 4 * i));
        return 0u;
    });
}
STDCALL_ORD(xlive, 5326, 5) {  // XSessionJoinRemote(h, count, *xuids, *private, ov)
    return with_session(a[0], a[4], [&](Session& s) {
        for (uint32_t i = 0; i < a[1]; ++i) s.add(rd64(a[2] + 8 * i), 0xFE, a[3] && rd32(a[3] + 4 * i));
        return 0u;
    });
}
STDCALL_ORD(xlive, 5325, 4) {  // XSessionLeaveLocal(h, count, *users, ov)
    return with_session(a[0], a[3], [&](Session& s) { return s.remove(local_xuid()), 0u; });
}
STDCALL_ORD(xlive, 5336, 4) {  // XSessionLeaveRemote(h, count, *xuids, ov)
    return with_session(a[0], a[3], [&](Session& s) {
        for (uint32_t i = 0; i < a[1]; ++i) s.remove(rd64(a[2] + 8 * i));
        return 0u;
    });
}
STDCALL_ORD(xlive, 5323, 4) {  // XSessionMigrateHost(h, user, *info, ov): this copy takes over
    return with_session(a[0], a[3], [&](Session& s) {
        if (!a[2]) return uint32_t(ERROR_INVALID_PARAMETER);
        host_session(s, a[2]);
        use_info(s, a[2]);
        s.flags |= HOST;
        return 0u;
    });
}
// XSESSION_LOCAL_DETAILS: 11 counts, nonce, info, arbitration id, pointer to the members,
// which follow it if there is room.
STDCALL_ORD(xlive, 5328, 4) {  // XSessionGetDetails(h, *size, *details, ov)
    return with_session(a[0], a[3], [&](Session& s) {
        constexpr uint32_t kDetails = 128, kMember = 16;
        const uint32_t room = rd32(a[1]), out = a[2];
        const auto count = uint32_t(s.members.size());
        if (!out || room < kDetails) {
            wr32(a[1], kDetails + count * kMember);
            return uint32_t(ERROR_INSUFFICIENT_BUFFER);
        }
        const uint32_t fits = std::min(count, (room - kDetails) / kMember);
        std::memset(rt::host_ptr(out), 0, kDetails);
        const uint32_t head[] = {s.host_user, 0, 0, s.flags, s.public_slots, s.private_slots,
                                 s.public_slots - std::min(s.public_slots, s.used(false)),
                                 s.private_slots - std::min(s.private_slots, s.used(true)), count, fits, s.state};
        for (uint32_t i = 0; i < std::size(head); ++i) wr32(out + 4 * i, head[i]);
        wr64(out + 48, s.nonce);
        std::memcpy(rt::host_ptr(out + 56), s.info, kInfoSize);
        wr32(out + 124, out + kDetails);
        for (uint32_t i = 0; i < fits; ++i) {
            const uint32_t m = out + kDetails + i * kMember;
            wr64(m, s.members[i].xuid);
            wr32(m + 8, s.members[i].user);
            wr32(m + 12, s.members[i].is_private);
        }
        return 0u;
    });
}

// ---- what only the online service could do ----
STDCALL_ORD(xlive, 5317, 6) { return complete(a[5], 0); }                       // XSessionWriteStats
STDCALL_ORD(xlive, 5329, 2) { return complete(a[1], 0); }                       // XSessionFlushStats
STDCALL_ORD(xlive, 5319, 11) { return complete(a[10], ERROR_FUNCTION_FAILED); } // XSessionSearchEx
STDCALL_ORD(xlive, 5320, 6) { return complete(a[5], ERROR_FUNCTION_FAILED); }   // XSessionSearchByID
STDCALL_ORD(xlive, 5321, 10) { return complete(a[9], ERROR_FUNCTION_FAILED); }  // XSessionSearch
STDCALL_ORD(xlive, 5333, 7) { return complete(a[6], ERROR_FUNCTION_FAILED); }   // XSessionArbitrationRegister
STDCALL_ORD(xlive, 5342, 4) { return complete(a[3], ERROR_FUNCTION_FAILED); }   // XSessionModifySkill
STDCALL_ORD(xlive, 5343, 5) { return complete(a[4], ERROR_FUNCTION_FAILED); }   // XSessionCalculateSkill
