"""(2026-11-26, after Longshot #2235 by the Longshot contributors; adapted to this tree's lift) RX_FP_NATIVE: the lifted code's
float ops as plain host ops, with no FPSR bookkeeping.

The lift keeps Arm's float results bit for bit, FPSR's cumulative flags included: every FPX1 guard computes the native result
and keeps it only when it provably raised no flag FPSR lacks; the fast float regions (recomp/fastfp.py) run their ops in an MXCSR
window as asm volatile and fall back to an exact copy of the region; the vector routes send a lane that is not finite (a NaN
lane, the Havok cloth's unused fourth lane: Longshot #2355's case) to the per-lane exact helpers. The game reads FPSR in no
function play runs (its MRS FPSR are in libc's fenv routines). Its FPCR is round to nearest with no DN; FZ is set and cleared
by the game itself, and this tree's host already makes the thread's MXCSR follow it (host/hos_thread.c hos_fpcr_sync: FTZ and
DAZ, at every lifted MSR FPCR and at a thread's and a fiber's start; ReLink 0a05c24). Then SSE's add, sub, mul, div, sqrt and
FMA give Arm's value but for a NaN's encoding (and, under FZ, a result rounded up to exactly 2^-126, where x86 detects
tininess after rounding and Arm before).

What this does: copies of the lift's two float headers with every keep test true, the vector routes' bad-lane tests empty, the
fast regions' ops plain intrinsics and their MXCSR window and guards gone, put ahead of the lift's on the include path
(ps5/build.py). Conversions, min/max, compares and the FRECPE/FRSQRTE estimates are left exact. The hot functions' own native
helpers (a64_hot_fp.inc, A64_NATIVE_FP) are not changed: they are native already.

A ceiling, not a proof: FPSR's flags and NaN encodings are no longer Arm's, and nothing checks that the game never reads them.
Upstream measured +12 % fps in the Market and +7 % at the lake on a PC whose lift had no native path at all; here the 680 hot
functions are native already, so the gain is the rest of the game's code. RX_FP_NATIVE unset or 0 (the default): the lift's
headers as they are, the build as before."""
import os
import re

HEADERS = ("a64_suyu.h", "a64_fpx.h")


def on(environ=os.environ):
    return environ.get("RX_FP_NATIVE", "0").strip().lower() not in ("0", "off", "false", "no", "")


def level(environ=os.environ):
    """0 off, 1 the above, 2 (TURBO6) also what HOST puts in place of the helpers"""
    v = environ.get("RX_FP_NATIVE", "0").strip()
    return 0 if not on(environ) else 2 if v == "2" else 1


ONE = r"\1 1"
# (upstream's, less its FPCR-write hook: this tree's lifted MSR FPCR calls hos_fpcr_sync already)
SUYU = [
    (r"^(#define RECOMP_FPX_OPEN\(c\)).*$", r"\1 ((void)(c), 1)", 1),
    (r"^(#define RECOMP_FPX_FIN(?:32|64)\(t\)).*$", ONE, 2),
    (r"^(#define RECOMP_FPX_BIG(?:32|64)\(t\))(?:.*\\\n)*.*$", ONE, 2),
    (r"^(#define RECOMP_FPX_KEEP(?:32|64)\(t, a, b\))(?:.*\\\n)*.*$", ONE, 2),
    (r"^(#define RECOMP_FPX_KEEPDIV(?:32|64)\(t, a\)).*$", ONE, 2),
    (r"^(#define RECOMP_FPX_FZOK(?:32|64)\(a, b\)).*$", ONE, 2),
    (r"^(#define RECOMP_FPX_FZSUM(?:32|64)\(t, a, b\))(?:.*\\\n)*.*$", ONE, 2),
    (r"^(#define RECOMP_FPX_MIDPOINT\(s\)).*$", r"\1 0", 1),
]
OP = ("#define A64_FF_OP(ins, d, a, b) ((d) = (ins)[0] == 'a' ? _mm_add_ps((a), (b)) : (ins)[0] == 's' ? "
      "_mm_sub_ps((a), (b)) : (ins)[0] == 'm' ? _mm_mul_ps((a), (b)) : _mm_div_ps((a), (b)))")
FN = r"static inline __attribute__\(\(always_inline\)\) "
FPX = [
    # the vector routes (A64_VFPX_SUM's add and sub, and mul): no lane is bad, and FZ's own lane tests go (MXCSR has FTZ/DAZ)
    (r"__m128i bad = a64_v_nonfin\(t\), r = t; \\$", r"__m128i bad = _mm_setzero_si128(), r = t; \\", 1),
    (r"^(        )if \(RECOMP_FPX_FZ\(c\)\) \{ \\$", r"\1if (0) { \\", 1),
    (r"__m128i bad = _mm_andnot_si128\(keep, _mm_set1_epi32\(-1\)\), r = t;$",
     r"__m128i bad = _mm_setzero_si128(), r = t; (void)keep;", 1),
    (r"^(        )if \(RECOMP_FPX_FZ\(c\)\) \{\n(            bad = _mm_or_si128\(bad, _mm_or_si128\(a64_v_subn\(a\), a64_v_subn\(b\)\)\);\n"
     r"            if \(c->fpsr & 8u\) \{   /\* \(flags raised: a tiny product)", r"\1if (0) {\n\2", 1),
    # the fast regions
    (r'^#define A64_FF_OP\(ins, d, a, b\) __asm__ volatile\("v".*$', OP, 1),
    (r'^#define A64_FF_SQRT\(d, a\) __asm__ volatile\("vsqrtss.*$', "#define A64_FF_SQRT(d, a) ((d) = _mm_sqrt_ps(a))", 1),
    # (the fast region's multiply-add stays the kit's asm: the console's flags do not enable FMA for the compiler's intrinsics,
    # and the asm needs no feature flag; its MXCSR window is gone all the same)
    ("(" + FN + r"unsigned a64_ff_begin\(const Ctx \*c\) \{)", r"\1 (void)c; return 0;", 1),
    ("(" + FN + r"int a64_ff_end\(Ctx \*c, unsigned m\) \{)", r"\1 (void)c; (void)m; return 1;", 1),
    ("(" + FN + r"void a64_ff_spoil_\(void\) \{)", r"\1 return;", 1),
    ("(" + FN + r"void a64_ff_guard_\(uint64_t v, int tiny\) \{)", r"\1 (void)v; (void)tiny; return;", 1),
    ("(" + FN + r"void a64_ff_vguard_\(__m128 r, int k, int tiny\) \{)", r"\1 (void)r; (void)k; (void)tiny; return;", 1),
]


# (2026-12-22, TURBO6) RX_FP_NATIVE=2: the helpers themselves are the host's instructions, in the hot functions too. Level 1 took the
# bookkeeping out of the lift's helpers and left the hot functions' own (a64_hot_fp.inc) as they were: around each float op a look at
# FPCR, a compare of the result with itself and a call kept for the odd case; for a vector op ten instructions around one. The rest of the
# game called a function for each. Here every one of those names is the op alone, in place, by macros at the end of the native a64_fpx.h
# (so the text the lift wrote does not change, and a name it does not know keeps the helper it had).
# What the result is, against level 1 for the hot functions: the same bits but for a NaN's (its sign and payload may be the host's), and
# FPSR's flags, which level 1 no longer kept elsewhere either. FPCR: round to nearest, FZ followed by the thread's MXCSR (hos_fpcr_sync:
# FTZ and DAZ), so a subnormal operand of a compare, a conversion or a square root is the zero Arm makes of it. Kept exact by hand:
# FRECPS and FRSQRTS of infinity times zero (2 and 1.5: a NaN result takes the exact body, FRSQRTS any that is not finite), FMAX / FMIN (NaN and signed zeros),
# conversions to integers (out of range and NaN take the exact body), an unordered FCMP (the lifted C's own else branch).
HOST = r"""
/* ---- RX_FP_NATIVE=2 (recomp/fp_native.py HOST): the float helpers as host instructions ---- */
#if RECOMP_FPX_HOST == 2 && defined(__FMA__)
#include <immintrin.h>
#define A64_FP_HOST 2
#define A64_HN static inline __attribute__((always_inline))
A64_HN uint64_t a64_h_add32(uint64_t a, uint64_t b) { return recomp_fpx_fb(recomp_fpx_f(a) + recomp_fpx_f(b)); }
A64_HN uint64_t a64_h_sub32(uint64_t a, uint64_t b) { return recomp_fpx_fb(recomp_fpx_f(a) - recomp_fpx_f(b)); }
A64_HN uint64_t a64_h_mul32(uint64_t a, uint64_t b) { return recomp_fpx_fb(recomp_fpx_f(a) * recomp_fpx_f(b)); }
A64_HN uint64_t a64_h_div32(uint64_t a, uint64_t b) { return recomp_fpx_fb(recomp_fpx_f(a) / recomp_fpx_f(b)); }
A64_HN uint64_t a64_h_fma32(uint64_t a, uint64_t b, uint64_t z) { return recomp_fpx_fb(__builtin_fmaf(recomp_fpx_f(a), recomp_fpx_f(b), recomp_fpx_f(z))); }
A64_HN uint64_t a64_h_sqrt32(uint64_t a) { return recomp_fpx_fb(_mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(recomp_fpx_f(a))))); }
A64_HN uint64_t a64_h_add64(uint64_t a, uint64_t b) { return recomp_fpx_db(recomp_fpx_d(a) + recomp_fpx_d(b)); }
A64_HN uint64_t a64_h_sub64(uint64_t a, uint64_t b) { return recomp_fpx_db(recomp_fpx_d(a) - recomp_fpx_d(b)); }
A64_HN uint64_t a64_h_mul64(uint64_t a, uint64_t b) { return recomp_fpx_db(recomp_fpx_d(a) * recomp_fpx_d(b)); }
A64_HN uint64_t a64_h_div64(uint64_t a, uint64_t b) { return recomp_fpx_db(recomp_fpx_d(a) / recomp_fpx_d(b)); }
A64_HN uint64_t a64_h_fma64(uint64_t a, uint64_t b, uint64_t z) { return recomp_fpx_db(__builtin_fma(recomp_fpx_d(a), recomp_fpx_d(b), recomp_fpx_d(z))); }
A64_HN uint64_t a64_h_sqrt64(uint64_t a) { return recomp_fpx_db(_mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(recomp_fpx_d(a))))); }
A64_HN uint64_t a64_h_recps32(Ctx *c, uint64_t a, uint64_t b) {
    const float r = __builtin_fmaf(-recomp_fpx_f(a), recomp_fpx_f(b), 2.0f);
    return RECOMP_LIKELY(r == r) ? recomp_fpx_fb(r) : recomp_fpe_recps32(c, a, b); }
A64_HN uint64_t a64_h_rsqrts32(Ctx *c, uint64_t a, uint64_t b) {
    const uint64_t r = recomp_fpx_fb(__builtin_fmaf(-recomp_fpx_f(a), recomp_fpx_f(b), 3.0f) * 0.5f);
    return RECOMP_LIKELY((r & 0x7f800000u) != 0x7f800000u) ? r : recomp_fpe_rsqrts32(c, a, b); }   /* (3 - a*b may overflow where its half does not) */
/* k lanes (4 or 2; of 2 the upper halves are read as zeros, and a sum or product of those is the zero Arm leaves there) */
A64_HN __m128 a64_h_ld(const uint64_t *s, int k) { return k == 4 ? _mm_loadu_ps((const float *)s) : _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)s)); }
A64_HN __m128 a64_h_el(const void *m, int k) { float x; memcpy(&x, m, 4); return k == 4 ? _mm_set1_ps(x) : _mm_movelh_ps(_mm_set1_ps(x), _mm_setzero_ps()); }
A64_HN __m128 a64_h_neg(__m128 a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))); }
A64_HN int a64_h_st(uint64_t *d, __m128 r) { _mm_storeu_ps((float *)d, r); return 1; }
A64_HN void a64_h_vadd32(uint64_t *d, const uint64_t *n, const uint64_t *m, int k) { a64_h_st(d, _mm_add_ps(a64_h_ld(n, k), a64_h_ld(m, k))); }
A64_HN void a64_h_vsub32(uint64_t *d, const uint64_t *n, const uint64_t *m, int k) { a64_h_st(d, _mm_sub_ps(a64_h_ld(n, k), a64_h_ld(m, k))); }
A64_HN void a64_h_vmul32(uint64_t *d, const uint64_t *n, const uint64_t *m, int k) { a64_h_st(d, _mm_mul_ps(a64_h_ld(n, k), a64_h_ld(m, k))); }
A64_HN int a64_h_mul32e(uint64_t *d, const uint64_t *n, const void *m, int k) { return a64_h_st(d, _mm_mul_ps(a64_h_ld(n, k), a64_h_el(m, k))); }
A64_HN int a64_h_fma32e(uint64_t *d, const uint64_t *n, const void *m, int k) { return a64_h_st(d, _mm_fmadd_ps(a64_h_ld(n, k), a64_h_el(m, k), a64_h_ld(d, k))); }
A64_HN int a64_h_fms32e(uint64_t *d, const uint64_t *n, const void *m, int k) { return a64_h_st(d, _mm_fmadd_ps(a64_h_neg(a64_h_ld(n, k)), a64_h_el(m, k), a64_h_ld(d, k))); }
A64_HN int a64_h_fma32v(uint64_t *d, const uint64_t *n, const uint64_t *m, int k) { return a64_h_st(d, _mm_fmadd_ps(a64_h_ld(n, k), a64_h_ld(m, k), a64_h_ld(d, k))); }
A64_HN int a64_h_fms32v(uint64_t *d, const uint64_t *n, const uint64_t *m, int k) { return a64_h_st(d, _mm_fmadd_ps(a64_h_neg(a64_h_ld(n, k)), a64_h_ld(m, k), a64_h_ld(d, k))); }
A64_HN int a64_h_vmul32_(uint64_t *d, const uint64_t *n, const uint64_t *m, int k) { return a64_h_st(d, _mm_mul_ps(a64_h_ld(n, k), a64_h_ld(m, k))); }
A64_HN int a64_h_div32v(uint64_t *d, const uint64_t *n, const uint64_t *m, int k) {
    __m128 b = a64_h_ld(m, k);
    if (k != 4) b = _mm_movelh_ps(b, _mm_set1_ps(1.0f));
    return a64_h_st(d, _mm_div_ps(a64_h_ld(n, k), b)); }
A64_HN int a64_h_cvtds(uint64_t *d, const uint64_t *n) { float f; memcpy(&f, n, 4); _mm_storeu_pd((double *)d, _mm_cvtss_sd(_mm_setzero_pd(), _mm_set_ss(f))); return 1; }
A64_HN int a64_h_cvtsd(uint64_t *d, const uint64_t *n) { double f; memcpy(&f, n, 8); _mm_storeu_ps((float *)d, _mm_cvtsd_ss(_mm_setzero_ps(), _mm_set_sd(f))); return 1; }
/* FCMP: 4 | lt | eq << 1, or 0 for an unordered pair (the lifted C's other branch). (A64_H_HIDE: clang 18 makes `x == 0.0f` an integer
   test when x's bits came from an integer, -fdenormal-fp-math or not; a subnormal then is not the zero it is under FZ. Hidden from it) */
#define A64_H_HIDE(x) __asm__("" : "+x"(x))
A64_HN uint32_t a64_h_fcmp32k(const void *pa, const void *pb) {
    float a, b; memcpy(&a, pa, 4); memcpy(&b, pb, 4); A64_H_HIDE(a);
    return __builtin_isunordered(a, b) ? 0u : 4u | (uint32_t)(a < b) | (uint32_t)(a == b) << 1; }
A64_HN uint32_t a64_h_fcmp64k(const void *pa, const void *pb) {
    double a, b; memcpy(&a, pa, 8); memcpy(&b, pb, 8); A64_H_HIDE(a);
    return __builtin_isunordered(a, b) ? 0u : 4u | (uint32_t)(a < b) | (uint32_t)(a == b) << 1; }
A64_HN int a64_h_fcmp32(Ctx *c, const void *pa, const void *pb) {
    float a, b; memcpy(&a, pa, 4); memcpy(&b, pb, 4); A64_H_HIDE(a);
    return __builtin_isunordered(a, b) ? 0 : a64_fcmp_set(c, a < b, a == b); }
A64_HN int a64_h_fcmp64(Ctx *c, const void *pa, const void *pb) {
    double a, b; memcpy(&a, pa, 8); memcpy(&b, pb, 8); A64_H_HIDE(a);
    return __builtin_isunordered(a, b) ? 0 : a64_fcmp_set(c, a < b, a == b); }
/* FCMGE / FCMGT / FCMEQ of lanes: a NaN lane is false on both */
A64_HN int a64_h_vfcmp(uint64_t *d, const uint64_t *n, const uint64_t *m, int k, int op) {
    __m128 a = _mm_loadu_ps((const float *)n); const __m128 b = _mm_loadu_ps((const float *)m);
    if (op == 2) A64_H_HIDE(a);
    const __m128 r = op == 0 ? _mm_cmpge_ps(a, b) : op == 1 ? _mm_cmpgt_ps(a, b) : _mm_cmpeq_ps(a, b);
    return a64_h_st(d, k == 4 ? r : _mm_movelh_ps(r, _mm_setzero_ps())); }
/* FCVTZS / FCVTZU, SCVTF / UCVTF: the kit's native conversions (a64_hot_fp.inc), here for the whole game; the odd case exact */
A64_HN uint64_t a64_h_fp_to_int(uint64_t bits, unsigned fp_bits, unsigned int_bits, unsigned is_signed, unsigned rmode, uint64_t fpcr, uint64_t *fpsr) {
    if (rmode == 3 && is_signed) {
        if (fp_bits == 32 && int_bits == 32) { const int32_t r = _mm_cvttss_si32(_mm_set_ss(recomp_fpx_f(bits))); if (RECOMP_LIKELY(r != INT32_MIN)) return (uint32_t)r; }
        else if (fp_bits == 32 && int_bits == 64) { const int64_t r = _mm_cvttss_si64(_mm_set_ss(recomp_fpx_f(bits))); if (RECOMP_LIKELY(r != INT64_MIN)) return (uint64_t)r; }
        else if (fp_bits == 64 && int_bits == 64) { const int64_t r = _mm_cvttsd_si64(_mm_set_sd(recomp_fpx_d(bits))); if (RECOMP_LIKELY(r != INT64_MIN)) return (uint64_t)r; }
        else if (fp_bits == 64 && int_bits == 32) { const int32_t r = _mm_cvttsd_si32(_mm_set_sd(recomp_fpx_d(bits))); if (RECOMP_LIKELY(r != INT32_MIN)) return (uint32_t)r; }
    } else if (rmode == 3 && !is_signed && int_bits == 32) {   /* (through 64 bits: negative and too large fall out together) */
        const int64_t r = fp_bits == 32 ? _mm_cvttss_si64(_mm_set_ss(recomp_fpx_f(bits))) : _mm_cvttsd_si64(_mm_set_sd(recomp_fpx_d(bits)));
        if (RECOMP_LIKELY((uint64_t)r <= 0xffffffffull)) return (uint64_t)r;
    }
    return recomp_fp_to_int(bits, fp_bits, int_bits, is_signed, rmode, fpcr, fpsr);
}
A64_HN uint64_t a64_h_fixed_to_fp(uint64_t bits, unsigned fp_bits, unsigned int_bits, unsigned fbits, unsigned is_signed, uint64_t fpcr, uint64_t *fpsr) {
    if (fbits == 0 && (int_bits == 32 || is_signed)) {
        const int64_t v = int_bits != 32 ? (int64_t)bits : is_signed ? (int64_t)(int32_t)(uint32_t)bits : (int64_t)(uint32_t)bits;
        return fp_bits == 32 ? recomp_fpx_fb((float)v) : recomp_fpx_db((double)v);
    }
    return recomp_fixed_to_fp(bits, fp_bits, int_bits, fbits, is_signed, fpcr, fpsr);
}
#define A64_HOT_FP_INC   /* (the hot functions' own helpers: not read, the names below stand for them) */
#define a64_nat_fp_to_int(b, f, i, s, r, cr, sr) a64_h_fp_to_int(b, f, i, s, r, cr, sr)
#define a64_nat_fixed_to_fp(b, f, i, n, s, cr, sr) a64_h_fixed_to_fp(b, f, i, n, s, cr, sr)
#define recomp_fp_to_int(b, f, i, s, r, cr, sr) a64_h_fp_to_int(b, f, i, s, r, cr, sr)
#define recomp_fixed_to_fp(b, f, i, n, s, cr, sr) a64_h_fixed_to_fp(b, f, i, n, s, cr, sr)
%s
#endif
"""
# (the helpers' names, without their prefix, and what stands for each: a64_fpx_ (the rest of the game), a64_fpx_hot_ and a64_fpx_nat_
# (the hot functions), a64_ff_ (a fast region))
SCALAR = {
    "add32_add32": "(c, a, b) a64_h_add32(a, b)", "sub32_sub32": "(c, a, b) a64_h_sub32(a, b)",
    "mul32_fma32": "(c, a, b, z) a64_h_mul32(a, b)", "fma32_fma32": "(c, a, b, z) a64_h_fma32(a, b, z)",
    "div32_div32": "(c, a, b) a64_h_div32(a, b)", "sqrt32_sqrt32": "(c, a) a64_h_sqrt32(a)",
    "add64_add64": "(c, a, b) a64_h_add64(a, b)", "sub64_sub64": "(c, a, b) a64_h_sub64(a, b)",
    "mul64_fma64": "(c, a, b, z) a64_h_mul64(a, b)", "fma64_fma64": "(c, a, b, z) a64_h_fma64(a, b, z)",
    "div64_div64": "(c, a, b) a64_h_div64(a, b)", "sqrt64_sqrt64": "(c, a) a64_h_sqrt64(a)",
    "recps32_recps32": "(c, a, b) a64_h_recps32(c, a, b)", "rsqrts32_rsqrts32": "(c, a, b) a64_h_rsqrts32(c, a, b)",
}
IN_REGION = ("add32_add32", "sub32_sub32", "mul32_fma32", "fma32_fma32", "div32_div32", "sqrt32_sqrt32")
VECTOR = [(p + op, "(c, d, n, m, k) a64_h_v%s(d, n, m, k)" % op.lstrip("v")) for p, ops in
          (("a64_vfpx_", ("add32", "sub32", "mul32")), ("a64_vfpx_nat_", ("add32", "sub32", "mul32")), ("a64_ff_", ("vadd32", "vsub32", "vmul32")))
          for op in ops]
LANES = [(p + op, "(c, d, n, m, k) a64_h_%s(d, n, m, k)" % ("vmul32_" if op == "mul32v" else op)) for p in ("a64_vfpx_", "a64_ff_")
         for op in ("mul32e", "fma32e", "fms32e", "mul32v", "fma32v", "fms32v", "div32v")]
OTHER = [
    ("a64_vfpx_mul32_elem", "(c, d, n, x) do { const uint32_t a64_h_x_ = (x); (void)a64_h_mul32e(d, n, &a64_h_x_, 4); } while (0)"),
    ("a64_vfpx_cvtds", "(c, d, n) a64_h_cvtds(d, n)"), ("a64_vfpx_cvtsd", "(c, d, n) a64_h_cvtsd(d, n)"),
    ("a64_fcmp32k", "(c, a, b) a64_h_fcmp32k(a, b)"), ("a64_fcmp64k", "(c, a, b) a64_h_fcmp64k(a, b)"),
    ("a64_fcmp32", "(c, a, b) a64_h_fcmp32(c, a, b)"), ("a64_fcmp64", "(c, a, b) a64_h_fcmp64(c, a, b)"),
    ("a64_vfcmp", "(c, d, n, m, k, op) a64_h_vfcmp(d, n, m, k, op)"),
    ("A64_FF_ON", "(c) ((void)(c), 1)"),
]


def host_block(text):
    """HOST with the macros: every helper shape a64_fpx.h defines (one the table does not hold keeps the lift's own, under its hot names too)"""
    lines = []

    def define(name, to):
        lines.append("#undef %s\n#define %s%s" % (name, name, to))
    for shape in sorted(set(re.findall(r"^A64_FPX_FN uint64_t a64_fpx_(\w+)\(", text, flags=re.M)) | set(SCALAR)):
        if shape in SCALAR:
            for p in ("a64_fpx_", "a64_fpx_hot_", "a64_fpx_nat_") + (("a64_ff_",) if shape in IN_REGION else ()):
                define(p + shape, SCALAR[shape])
        else:
            define("a64_fpx_nat_" + shape, " a64_fpx_hot_" + shape)
    for name, to in VECTOR + LANES + OTHER:
        define(name, to)
    return HOST.replace("%s\n#endif", "\n".join(lines) + "\n#endif")


def patched(name, text):
    for pat, rep, want in SUYU if name == "a64_suyu.h" else FPX:
        text, n = re.subn(pat, lambda m, rep=rep: m.expand(rep), text, flags=re.M)
        if n != want:
            raise SystemExit("RX_FP_NATIVE: %s: %r matched %d times, not %d (the lift's header changed)" % (name, pat, n, want))
    if name == "a64_fpx.h" and level() == 2:
        text = text.rstrip("\n") + "\n" + host_block(text)
    return "/* RX_FP_NATIVE (recomp/fp_native.py): a copy with the FPSR bookkeeping taken out */\n" + text


def write(gen, out):
    """The native copies of gen's float headers in out; returns out"""
    os.makedirs(out, exist_ok=True)
    for name in HEADERS:
        with open(os.path.join(gen, name), encoding="utf-8") as f:
            text = patched(name, f.read())
        dst = os.path.join(out, name)
        if not os.path.isfile(dst) or open(dst, encoding="utf-8").read() != text:
            with open(dst, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
    return out
