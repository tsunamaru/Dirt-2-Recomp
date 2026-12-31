// Shared by the xlive.dll shims (xlive.cpp, xnet.cpp, xsession.cpp).
#pragma once

#include "../shim.h"
#include "lan_link.h"

namespace shim::live {

// Completes an XOVERLAPPED at once and returns ERROR_IO_PENDING, as real GFWL does;
// without one, returns the result.
uint32_t complete(uint32_t overlapped, uint32_t result, uint32_t info = 0);  //-V1071 a request finished in the background returns to nobody

// The signed-in player's id: the same on every start, and different on every computer.
uint64_t local_xuid();

// ---- xnet.cpp ----
constexpr uint32_t kXnAddrSize = 36, kKeySize = 16;

lan::Link& link();
lan::Addr read_xnaddr(uint32_t p);
void write_xnaddr(uint32_t p, const lan::Addr& a);
lan::Kid read_kid(uint32_t p);
void write_kid(uint32_t p, const lan::Kid& kid);
// A new session id and key for LAN play.
void create_key(uint32_t kid_out, uint32_t key_out);

}  // namespace shim::live
