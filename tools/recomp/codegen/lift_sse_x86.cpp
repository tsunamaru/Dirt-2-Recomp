// SSE / SSE2 instructions for hosts that have them: each becomes the intrinsic
// for the same instruction, so results are the original's bit for bit, including
// the rcp/rsqrt approximations, and registers stay whole. Emitted next to the
// portable version of lift_sse.cpp, under RECOMP_SSE.
#include "codegen/fn_lifter.h"

namespace recomp {

namespace {

bool is_xmm(const ZydisDecodedOperand& o) {
    return o.type == ZYDIS_OPERAND_TYPE_REGISTER && ZydisRegisterGetClass(o.reg.value) == ZYDIS_REGCLASS_XMM;
}
std::string xmm(const ZydisDecodedOperand& o) { return std::format("xmm{}", o.reg.value - ZYDIS_REGISTER_XMM0); }

const char* const kPredicates[8] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"};

}  // namespace

bool FnLifter::lift_sse_x86(LInsn& li) {
    const Insn& in = li.in;
    const ZydisMnemonic m = in.mnem();
    const int n = in.nops();
    if (n < 1) return false;
    const uint32_t need = li.live_out & li.writes;
    const ZydisDecodedOperand& o0 = in.op(0);
    const ZydisDecodedOperand* o1 = n > 1 ? &in.op(1) : nullptr;
    const uint32_t imm = n > 2 && in.op(2).type == ZYDIS_OPERAND_TYPE_IMMEDIATE ? uint32_t(in.op(2).imm.value.u)
                         : (o1 && o1->type == ZYDIS_OPERAND_TYPE_IMMEDIATE ? uint32_t(o1->imm.value.u) : 0);

    // Sources as __m128: whole, or a scalar whose memory form is 32 or 64 bits.
    auto whole = [&](const ZydisDecodedOperand& o) { return is_xmm(o) ? xmm(o) : std::format("rdps({})", ea(o)); };
    auto low32 = [&](const ZydisDecodedOperand& o) { return is_xmm(o) ? xmm(o) : std::format("rdss({})", ea(o)); };
    auto low64 = [&](const ZydisDecodedOperand& o) { return is_xmm(o) ? xmm(o) : std::format("rdsd({})", ea(o)); };
    auto set = [&](const std::string& v) { line("{} = {};", xmm(o0), v); };
    // d = f(d, s) on float, double and integer lanes.
    auto ps = [&](const char* f) { set(std::format("_mm_{}({}, {})", f, xmm(o0), whole(*o1))); };
    auto pd = [&](const char* f) { set(std::format("(__m128)_mm_{}((__m128d){}, (__m128d){})", f, xmm(o0), whole(*o1))); };
    auto pi = [&](const char* f) { set(std::format("(__m128)_mm_{}((__m128i){}, (__m128i){})", f, xmm(o0), whole(*o1))); };
    auto ss = [&](const char* f) { set(std::format("_mm_{}({}, {})", f, xmm(o0), low32(*o1))); };
    auto sd = [&](const char* f) { set(std::format("(__m128)_mm_{}((__m128d){}, (__m128d){})", f, xmm(o0), low64(*o1))); };
    // Low lane of f(s), the rest of d.
    auto unary_ss = [&](const char* f) { set(std::format("_mm_move_ss({}, _mm_{}({}))", xmm(o0), f, low32(*o1))); };
    auto shift = [&](const char* by_imm, const char* by_reg) {
        if (o1->type == ZYDIS_OPERAND_TYPE_IMMEDIATE) set(std::format("(__m128)_mm_{}((__m128i){}, {})", by_imm, xmm(o0), imm));
        else pi(by_reg);
    };
    auto comis = [&](bool dbl) {
        const char* t = dbl ? "double" : "float";
        auto value = [&](const std::string& x) {
            return dbl ? std::format("_mm_cvtsd_f64((__m128d){})", x) : std::format("_mm_cvtss_f32({})", x);
        };
        line("const {} a = {}, b = {};", t, value(xmm(o0)), value(dbl ? low64(*o1) : low32(*o1)));
        line("const uint32_t un = (a != a) || (b != b);");
        if (need & F_ZF) line("zf = un || a == b;");
        if (need & F_PF) line("pf = un;");
        if (need & F_CF) line("cf = un || a < b;");
        if (need & F_OF) line("of = 0;");
        if (need & F_SF) line("sf = 0;");
        if (need & F_AF) line("af = 0;");
    };

    switch (m) {
        // ---- moves ----
        case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS: case ZYDIS_MNEMONIC_MOVAPD:
        case ZYDIS_MNEMONIC_MOVUPD: case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVDQU:
        case ZYDIS_MNEMONIC_LDDQU: case ZYDIS_MNEMONIC_MOVNTPS: case ZYDIS_MNEMONIC_MOVNTDQ:
            if (is_xmm(o0)) set(whole(*o1));  //-V522 all but the control instructions have two operands
            else line("wrps({}, {});", ea(o0), xmm(*o1));
            return true;
        case ZYDIS_MNEMONIC_MOVSS:
            if (!is_xmm(o0)) line("wrss({}, {});", ea(o0), xmm(*o1));
            else if (is_xmm(*o1)) ss("move_ss");
            else set(low32(*o1));
            return true;
        case ZYDIS_MNEMONIC_MOVSD:
            if (!is_xmm(o0)) line("wrsd({}, {});", ea(o0), xmm(*o1));
            else if (is_xmm(*o1)) sd("move_sd");
            else set(low64(*o1));
            return true;
        case ZYDIS_MNEMONIC_MOVQ:
            if (!is_xmm(o0)) line("wrsd({}, {});", ea(o0), xmm(*o1));
            else if (is_xmm(*o1)) set(std::format("(__m128)_mm_move_epi64((__m128i){})", xmm(*o1)));
            else set(low64(*o1));
            return true;
        case ZYDIS_MNEMONIC_MOVD:
            if (is_xmm(o0)) set(std::format("(__m128)_mm_cvtsi32_si128((int){})", rd(*o1)));
            else raw(wr(o0, std::format("(uint32_t)_mm_cvtsi128_si32((__m128i){})", xmm(*o1))));
            return true;
        case ZYDIS_MNEMONIC_MOVLPS: case ZYDIS_MNEMONIC_MOVLPD:
            if (is_xmm(o0)) sd("move_sd");
            else line("wrsd({}, {});", ea(o0), xmm(*o1));
            return true;
        case ZYDIS_MNEMONIC_MOVHPS: case ZYDIS_MNEMONIC_MOVHPD:
            if (is_xmm(o0)) sd("unpacklo_pd");
            else line("wrsd({0}, _mm_movehl_ps({1}, {1}));", ea(o0), xmm(*o1));
            return true;
        case ZYDIS_MNEMONIC_MOVLHPS: ps("movelh_ps"); return true;
        case ZYDIS_MNEMONIC_MOVHLPS: ps("movehl_ps"); return true;

        // ---- float arithmetic ----
        case ZYDIS_MNEMONIC_ADDPS: ps("add_ps"); return true;
        case ZYDIS_MNEMONIC_SUBPS: ps("sub_ps"); return true;
        case ZYDIS_MNEMONIC_MULPS: ps("mul_ps"); return true;
        case ZYDIS_MNEMONIC_DIVPS: ps("div_ps"); return true;
        case ZYDIS_MNEMONIC_MINPS: ps("min_ps"); return true;
        case ZYDIS_MNEMONIC_MAXPS: ps("max_ps"); return true;
        case ZYDIS_MNEMONIC_SQRTPS: set(std::format("_mm_sqrt_ps({})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_RSQRTPS: set(std::format("_mm_rsqrt_ps({})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_RCPPS: set(std::format("_mm_rcp_ps({})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_ADDPD: pd("add_pd"); return true;
        case ZYDIS_MNEMONIC_SUBPD: pd("sub_pd"); return true;
        case ZYDIS_MNEMONIC_MULPD: pd("mul_pd"); return true;
        case ZYDIS_MNEMONIC_DIVPD: pd("div_pd"); return true;
        case ZYDIS_MNEMONIC_MINPD: pd("min_pd"); return true;
        case ZYDIS_MNEMONIC_MAXPD: pd("max_pd"); return true;
        case ZYDIS_MNEMONIC_SQRTPD: set(std::format("(__m128)_mm_sqrt_pd((__m128d){})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_ADDSS: ss("add_ss"); return true;
        case ZYDIS_MNEMONIC_SUBSS: ss("sub_ss"); return true;
        case ZYDIS_MNEMONIC_MULSS: ss("mul_ss"); return true;
        case ZYDIS_MNEMONIC_DIVSS: ss("div_ss"); return true;
        case ZYDIS_MNEMONIC_MINSS: ss("min_ss"); return true;
        case ZYDIS_MNEMONIC_MAXSS: ss("max_ss"); return true;
        case ZYDIS_MNEMONIC_SQRTSS: unary_ss("sqrt_ss"); return true;
        case ZYDIS_MNEMONIC_RSQRTSS: unary_ss("rsqrt_ss"); return true;
        case ZYDIS_MNEMONIC_RCPSS: unary_ss("rcp_ss"); return true;
        case ZYDIS_MNEMONIC_ADDSD: sd("add_sd"); return true;
        case ZYDIS_MNEMONIC_SUBSD: sd("sub_sd"); return true;
        case ZYDIS_MNEMONIC_MULSD: sd("mul_sd"); return true;
        case ZYDIS_MNEMONIC_DIVSD: sd("div_sd"); return true;
        case ZYDIS_MNEMONIC_MINSD: sd("min_sd"); return true;
        case ZYDIS_MNEMONIC_MAXSD: sd("max_sd"); return true;
        case ZYDIS_MNEMONIC_SQRTSD: sd("sqrt_sd"); return true;

        // ---- bitwise ----
        case ZYDIS_MNEMONIC_ANDPS: case ZYDIS_MNEMONIC_ANDPD: ps("and_ps"); return true;
        case ZYDIS_MNEMONIC_ANDNPS: case ZYDIS_MNEMONIC_ANDNPD: ps("andnot_ps"); return true;
        case ZYDIS_MNEMONIC_ORPS: case ZYDIS_MNEMONIC_ORPD: ps("or_ps"); return true;
        case ZYDIS_MNEMONIC_PAND: pi("and_si128"); return true;
        case ZYDIS_MNEMONIC_PANDN: pi("andnot_si128"); return true;
        case ZYDIS_MNEMONIC_POR: pi("or_si128"); return true;
        case ZYDIS_MNEMONIC_XORPS: case ZYDIS_MNEMONIC_XORPD: case ZYDIS_MNEMONIC_PXOR:
            if (is_xmm(*o1) && o1->reg.value == o0.reg.value) set("_mm_setzero_ps()");
            else if (m == ZYDIS_MNEMONIC_PXOR) pi("xor_si128");
            else ps("xor_ps");
            return true;

        // ---- shuffles ----
        case ZYDIS_MNEMONIC_SHUFPS: set(std::format("_mm_shuffle_ps({}, {}, {})", xmm(o0), whole(*o1), imm & 255)); return true;
        case ZYDIS_MNEMONIC_SHUFPD:
            set(std::format("(__m128)_mm_shuffle_pd((__m128d){}, (__m128d){}, {})", xmm(o0), whole(*o1), imm & 3));
            return true;
        case ZYDIS_MNEMONIC_PSHUFD: set(std::format("(__m128)_mm_shuffle_epi32((__m128i){}, {})", whole(*o1), imm & 255)); return true;
        case ZYDIS_MNEMONIC_PSHUFLW: set(std::format("(__m128)_mm_shufflelo_epi16((__m128i){}, {})", whole(*o1), imm & 255)); return true;
        case ZYDIS_MNEMONIC_PSHUFHW: set(std::format("(__m128)_mm_shufflehi_epi16((__m128i){}, {})", whole(*o1), imm & 255)); return true;
        case ZYDIS_MNEMONIC_UNPCKLPS: ps("unpacklo_ps"); return true;
        case ZYDIS_MNEMONIC_UNPCKHPS: ps("unpackhi_ps"); return true;
        case ZYDIS_MNEMONIC_UNPCKLPD: pd("unpacklo_pd"); return true;
        case ZYDIS_MNEMONIC_UNPCKHPD: pd("unpackhi_pd"); return true;
        case ZYDIS_MNEMONIC_PUNPCKLBW: pi("unpacklo_epi8"); return true;
        case ZYDIS_MNEMONIC_PUNPCKHBW: pi("unpackhi_epi8"); return true;
        case ZYDIS_MNEMONIC_PUNPCKLWD: pi("unpacklo_epi16"); return true;
        case ZYDIS_MNEMONIC_PUNPCKHWD: pi("unpackhi_epi16"); return true;
        case ZYDIS_MNEMONIC_PUNPCKLDQ: pi("unpacklo_epi32"); return true;
        case ZYDIS_MNEMONIC_PUNPCKHDQ: pi("unpackhi_epi32"); return true;
        case ZYDIS_MNEMONIC_PUNPCKLQDQ: pi("unpacklo_epi64"); return true;
        case ZYDIS_MNEMONIC_PUNPCKHQDQ: pi("unpackhi_epi64"); return true;
        case ZYDIS_MNEMONIC_PACKUSWB: pi("packus_epi16"); return true;
        case ZYDIS_MNEMONIC_PACKSSDW: pi("packs_epi32"); return true;
        case ZYDIS_MNEMONIC_PACKSSWB: pi("packs_epi16"); return true;

        // ---- compares ----
        case ZYDIS_MNEMONIC_CMPPS: ps(std::format("cmp{}_ps", kPredicates[imm & 7]).c_str()); return true;
        case ZYDIS_MNEMONIC_CMPPD: pd(std::format("cmp{}_pd", kPredicates[imm & 7]).c_str()); return true;
        case ZYDIS_MNEMONIC_CMPSS: ss(std::format("cmp{}_ss", kPredicates[imm & 7]).c_str()); return true;
        case ZYDIS_MNEMONIC_CMPSD:
            if (in.ins.meta.isa_ext != ZYDIS_ISA_EXT_SSE2) return false;
            sd(std::format("cmp{}_sd", kPredicates[imm & 7]).c_str());
            return true;
        case ZYDIS_MNEMONIC_COMISS: case ZYDIS_MNEMONIC_UCOMISS: comis(false); return true;
        case ZYDIS_MNEMONIC_COMISD: case ZYDIS_MNEMONIC_UCOMISD: comis(true); return true;
        case ZYDIS_MNEMONIC_PCMPEQB: pi("cmpeq_epi8"); return true;
        case ZYDIS_MNEMONIC_PCMPEQW: pi("cmpeq_epi16"); return true;
        case ZYDIS_MNEMONIC_PCMPEQD: pi("cmpeq_epi32"); return true;
        case ZYDIS_MNEMONIC_PCMPGTB: pi("cmpgt_epi8"); return true;
        case ZYDIS_MNEMONIC_PCMPGTW: pi("cmpgt_epi16"); return true;
        case ZYDIS_MNEMONIC_PCMPGTD: pi("cmpgt_epi32"); return true;

        // ---- integer arithmetic ----
        case ZYDIS_MNEMONIC_PADDB: pi("add_epi8"); return true;
        case ZYDIS_MNEMONIC_PADDW: pi("add_epi16"); return true;
        case ZYDIS_MNEMONIC_PADDD: pi("add_epi32"); return true;
        case ZYDIS_MNEMONIC_PADDQ: pi("add_epi64"); return true;
        case ZYDIS_MNEMONIC_PSUBB: pi("sub_epi8"); return true;
        case ZYDIS_MNEMONIC_PSUBW: pi("sub_epi16"); return true;
        case ZYDIS_MNEMONIC_PSUBD: pi("sub_epi32"); return true;
        case ZYDIS_MNEMONIC_PSUBQ: pi("sub_epi64"); return true;
        case ZYDIS_MNEMONIC_PADDSW: pi("adds_epi16"); return true;
        case ZYDIS_MNEMONIC_PMAXSW: pi("max_epi16"); return true;
        case ZYDIS_MNEMONIC_PMINSW: pi("min_epi16"); return true;
        case ZYDIS_MNEMONIC_PMULLW: pi("mullo_epi16"); return true;

        // ---- shifts ----
        case ZYDIS_MNEMONIC_PSRLDQ: set(std::format("(__m128)_mm_srli_si128((__m128i){}, {})", xmm(o0), imm & 255)); return true;
        case ZYDIS_MNEMONIC_PSLLDQ: set(std::format("(__m128)_mm_slli_si128((__m128i){}, {})", xmm(o0), imm & 255)); return true;
        case ZYDIS_MNEMONIC_PSRLQ: shift("srli_epi64", "srl_epi64"); return true;
        case ZYDIS_MNEMONIC_PSLLQ: shift("slli_epi64", "sll_epi64"); return true;
        case ZYDIS_MNEMONIC_PSRLD: shift("srli_epi32", "srl_epi32"); return true;
        case ZYDIS_MNEMONIC_PSLLD: shift("slli_epi32", "sll_epi32"); return true;
        case ZYDIS_MNEMONIC_PSRAD: shift("srai_epi32", "sra_epi32"); return true;
        case ZYDIS_MNEMONIC_PSRLW: shift("srli_epi16", "srl_epi16"); return true;
        case ZYDIS_MNEMONIC_PSLLW: shift("slli_epi16", "sll_epi16"); return true;
        case ZYDIS_MNEMONIC_PSRAW: shift("srai_epi16", "sra_epi16"); return true;

        // ---- conversions (rounding: LDMXCSR below sets the host's mode) ----
        case ZYDIS_MNEMONIC_CVTSI2SS: set(std::format("_mm_cvtsi32_ss({}, (int){})", xmm(o0), rd(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTSI2SD:
            set(std::format("(__m128)_mm_cvtsi32_sd((__m128d){}, (int){})", xmm(o0), rd(*o1)));
            return true;
        case ZYDIS_MNEMONIC_CVTTSS2SI: raw(wr(o0, std::format("(uint32_t)_mm_cvttss_si32({})", low32(*o1)))); return true;
        case ZYDIS_MNEMONIC_CVTSS2SI: raw(wr(o0, std::format("(uint32_t)_mm_cvtss_si32({})", low32(*o1)))); return true;
        case ZYDIS_MNEMONIC_CVTTSD2SI: raw(wr(o0, std::format("(uint32_t)_mm_cvttsd_si32((__m128d){})", low64(*o1)))); return true;
        case ZYDIS_MNEMONIC_CVTSD2SI: raw(wr(o0, std::format("(uint32_t)_mm_cvtsd_si32((__m128d){})", low64(*o1)))); return true;
        case ZYDIS_MNEMONIC_CVTSS2SD: set(std::format("(__m128)_mm_cvtss_sd((__m128d){}, {})", xmm(o0), low32(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTSD2SS: set(std::format("_mm_cvtsd_ss({}, (__m128d){})", xmm(o0), low64(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTPS2PD: set(std::format("(__m128)_mm_cvtps_pd({})", low64(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTPD2PS: set(std::format("_mm_cvtpd_ps((__m128d){})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTDQ2PS: set(std::format("_mm_cvtepi32_ps((__m128i){})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTDQ2PD: set(std::format("(__m128)_mm_cvtepi32_pd((__m128i){})", low64(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTTPS2DQ: set(std::format("(__m128)_mm_cvttps_epi32({})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTPS2DQ: set(std::format("(__m128)_mm_cvtps_epi32({})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTTPD2DQ: set(std::format("(__m128)_mm_cvttpd_epi32((__m128d){})", whole(*o1))); return true;
        case ZYDIS_MNEMONIC_CVTPD2DQ: set(std::format("(__m128)_mm_cvtpd_epi32((__m128d){})", whole(*o1))); return true;

        // ---- masks and lane access ----
        case ZYDIS_MNEMONIC_MOVMSKPS: raw(wr(o0, std::format("(uint32_t)_mm_movemask_ps({})", xmm(*o1)))); return true;
        case ZYDIS_MNEMONIC_MOVMSKPD: raw(wr(o0, std::format("(uint32_t)_mm_movemask_pd((__m128d){})", xmm(*o1)))); return true;
        case ZYDIS_MNEMONIC_PMOVMSKB: raw(wr(o0, std::format("(uint32_t)_mm_movemask_epi8((__m128i){})", xmm(*o1)))); return true;
        case ZYDIS_MNEMONIC_PEXTRW:
            raw(wr(o0, std::format("(uint32_t)_mm_extract_epi16((__m128i){}, {})", xmm(*o1), imm & 7)));
            return true;
        case ZYDIS_MNEMONIC_PINSRW:
            set(std::format("(__m128)_mm_insert_epi16((__m128i){}, (int){}, {})", xmm(o0), rd(*o1), imm & 7));
            return true;

        // ---- control: the guest's rounding and denormal modes apply to the host's SSE unit ----
        case ZYDIS_MNEMONIC_LDMXCSR:
            line("c->mxcsr = rd32({}); _mm_setcsr((c->mxcsr & 0xFFFFu) | 0x1F80u);", ea(o0));
            return true;
        case ZYDIS_MNEMONIC_STMXCSR:
            line("wr32({}, c->mxcsr);", ea(o0));  // without the sticky exception flags
            return true;
        default: return false;
    }
}

}  // namespace recomp
