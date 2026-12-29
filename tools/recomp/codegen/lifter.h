// Translates discovered functions to C against runtime/include/recomp/x86.h.
#pragma once

#include <cstddef>
#include <map>
#include <map>
#include <set>
#include <string>

#include "analysis/discovery.h"

namespace recomp {

struct LiftOptions {
    std::string out_dir = "generated";
    bool include_dead = false;     // lift unreferenced (gap-scanned) functions too
    bool check_esp = false;        // debug: report functions whose ret sees a different esp than entry
    size_t funcs_per_file = 300;
    // Functions the host replaces: the lifted body is emitted as f_XXXXXXXX_orig
    // (declared in its own file only) and the host defines f_XXXXXXXX, which may
    // call it. funcs.h and every caller stay unchanged.
    std::set<uint32_t> hooks;
    // Hooks marked "cdecl N": the host defines uint32_t h_XXXXXXXX(N stack
    // arguments) returning eax, and no other guest register is involved, so
    // direct callers need not write theirs back.
    std::map<uint32_t, int> cdecl_hooks;
    // Functions that take most of the time in play. They go into files of their
    // own, so they end up next to each other in memory and can be inlined into
    // one another; elsewhere in 60 MB of code each would be a page of its own.
    std::set<uint32_t> hot;
    size_t hot_per_file = 5000;
    size_t hot_callee_insns = 40;  // smaller functions they call are treated the same
};

struct LiftStats {
    size_t functions = 0, instructions = 0, files = 0;
    size_t unimplemented = 0;      // instruction sites emitted as recomp_unimpl
    size_t live_in_flags = 0;      // functions reading flags they never set
    size_t resumable = 0;          // functions with SEH landing pads
    std::map<std::string, size_t> unimpl_by_mnemonic;
};

bool lift_program(const PeImage& img, const Disasm& dis, const Discovery& disc, const LiftOptions& opt,
                  LiftStats& stats, std::string& error);

}  // namespace recomp
