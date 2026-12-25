"""(2026-12-22, TURBO6 / LF3) The lifted C of the single-lane float forms, and of the lane and bit moves around them, so that a value
stays in a vector register from one instruction to the next.

The lift writes a scalar float op as integers: `_v=<op>(c,_a,_b); a64_vset64(c->vreg[d],_v);` with _a, _b and _v uint64_t. The op itself
is one instruction, but its result went from the vector unit to a general register and back (two moves, ~6 cycles) before it was
stored, and the next op took it from the context by a general register again: a chain of four FMADDs took ~70 cycles where the
console's processor needs 20. FADD, FSUB and FSQRT went through arrays of lanes, MOV Vd.D[1] and MOV Vd.S[i] through arrays of bytes, AND,
ORR, EOR and BSL of 16 bytes through general registers. (the village, 22 Dec: 27-33 % of the game's own time was at such code.)

Only the way the result is written changes here, never the op: a64_vset32 (a lane's bits, the rest zero), a64_vsetd, a64_vset32x2 /
a64_vset32x4 (lanes made one by one), a64_vins / a64_vlane (element moves), a64_vset_bits (16-byte logic), a64_st16 (STR Q in one
store). The helpers are in HEADER, at the end of a64_fpx.h: exact, the same bits on every build; with RX_FP_NATIVE=2 the op's
result reaches them as a float (recomp/fp_native.py) and no general register is left in the chain.

edit() works on the written C, the last of the lift's edits (recomp/chunks.py _edit_marks: after the game's patches and the groups of page
marks, which match the kit's own text). A64_SCALAR_FP (lift time, so in the lift key): 0 writes the C as before."""
import os
import re

import a64_lift

HEADER = r"""
/* ---- (hookshot, recomp/scalarfp.py) results written whole from a vector register ---- */
#define A64_SV static inline __attribute__((always_inline))
typedef long long a64_v2di_ __attribute__((vector_size(16), aligned(1), may_alias));
A64_SV a64_v2di_ a64_vl(const uint64_t *s) { return *(const a64_v2di_ *)s; }
#define a64_vset_bits(d, x) (*(a64_v2di_ *)(d) = (x))
#if RECOMP_FPX_HOST == 2
typedef int a64_v4si_ __attribute__((vector_size(16), aligned(1), may_alias));
typedef short a64_v8hi_ __attribute__((vector_size(16), aligned(1), may_alias));
typedef signed char a64_v16qi_ __attribute__((vector_size(16), aligned(1), may_alias));
/* one lane's bits, the rest zero */
A64_SV void a64_vset32(uint64_t *d, uint32_t v) { _mm_storeu_ps((float *)d, _mm_set_ss(recomp_fpx_f(v))); }
A64_SV void a64_vsetd(uint64_t *d, uint64_t v) { _mm_storeu_pd((double *)d, _mm_set_sd(recomp_fpx_d(v))); }
A64_SV void a64_vset32x2(uint64_t *d, uint32_t a, uint32_t b) {
    _mm_storeu_ps((float *)d, _mm_unpacklo_ps(_mm_set_ss(recomp_fpx_f(a)), _mm_set_ss(recomp_fpx_f(b)))); }
A64_SV void a64_vset32x4(uint64_t *d, uint32_t a, uint32_t b, uint32_t e, uint32_t f) {
    _mm_storeu_ps((float *)d, _mm_setr_ps(recomp_fpx_f(a), recomp_fpx_f(b), recomp_fpx_f(e), recomp_fpx_f(f))); }
/* MOV Vd.<T>[i], Vn.<T>[j]: w bytes at byte p of s to byte o of d, the rest of d kept */
A64_SV void a64_vins(uint64_t *d, int o, const uint64_t *s, int p, int w) {
    if (w == 8) { a64_v2di_ x = *(const a64_v2di_ *)d; const a64_v2di_ y = *(const a64_v2di_ *)s; x[o >> 3 & 1] = y[p >> 3 & 1]; *(a64_v2di_ *)d = x; }
    else if (w == 4) { a64_v4si_ x = *(const a64_v4si_ *)d; const a64_v4si_ y = *(const a64_v4si_ *)s; x[o >> 2 & 3] = y[p >> 2 & 3]; *(a64_v4si_ *)d = x; }
    else if (w == 2) { a64_v8hi_ x = *(const a64_v8hi_ *)d; const a64_v8hi_ y = *(const a64_v8hi_ *)s; x[o >> 1 & 7] = y[p >> 1 & 7]; *(a64_v8hi_ *)d = x; }
    else { a64_v16qi_ x = *(const a64_v16qi_ *)d; const a64_v16qi_ y = *(const a64_v16qi_ *)s; x[o & 15] = y[p & 15]; *(a64_v16qi_ *)d = x; }
}
/* MOV Sd / Dd, Vn.<T>[i]: w bytes at byte p of s, the rest zero */
A64_SV void a64_vlane(uint64_t *d, const uint64_t *s, int p, int w) {
    if (w == 8) { double x; memcpy(&x, (const uint8_t *)s + p, 8); _mm_storeu_pd((double *)d, _mm_set_sd(x)); }
    else { float x; memcpy(&x, (const uint8_t *)s + p, 4); _mm_storeu_ps((float *)d, _mm_set_ss(x)); }
}
/* STR Q: one store */
A64_SV void a64_st16_sp(GuestContext *c, uint64_t a, const uint64_t *s) { (void)c; const __m128i x = _mm_loadu_si128((const __m128i *)s); _mm_storeu_si128((__m128i *)A64_PTR(a), x); }
A64_SV void a64_st16(GuestContext *c, uint64_t a, const uint64_t *s) { a64_st16_sp(c, a, s); A64_MARK(a, 16); }
#else
static inline void a64_vset32(uint64_t *d, uint32_t v) { a64_vset64(d, v); }
static inline void a64_vsetd(uint64_t *d, uint64_t v) { a64_vset64(d, v); }
static inline void a64_vset32x2(uint64_t *d, uint32_t a, uint32_t b) { a64_vset64(d, a | (uint64_t)b << 32); }
static inline void a64_vset32x4(uint64_t *d, uint32_t a, uint32_t b, uint32_t e, uint32_t f) { a64_vset128(d, a | (uint64_t)b << 32, e | (uint64_t)f << 32); }
static inline void a64_vins(uint64_t *d, int o, const uint64_t *s, int p, int w) { uint8_t t[16]; memcpy(t, s, 16); memcpy((uint8_t *)d + o, t + p, w); }
static inline void a64_vlane(uint64_t *d, const uint64_t *s, int p, int w) { uint64_t e = 0; memcpy(&e, (const uint8_t *)s + p, w); a64_vset64(d, e); }
static inline void a64_st16_sp(GuestContext *c, uint64_t a, const uint64_t *s) { recomp_stp64_sp(c, a, s[0], s[1]); }
static inline void a64_st16(GuestContext *c, uint64_t a, const uint64_t *s) { recomp_stp64(c, a, s[0], s[1]); }
#endif
"""

V = r"c->vreg\[\d+\]"
OP32 = r"a64_(?:fpx_nat|fpx_hot|fpx|ff)_(?:mul32_fma32|fma32_fma32|div32_div32)"
OP64 = r"a64_(?:fpx_nat|fpx_hot|fpx|ff)_(?:mul64_fma64|fma64_fma64|div64_div64)"
ADD32 = r"a64_(?:fpx_nat|fpx_hot|fpx|ff)_(?:add32_add32|sub32_sub32)"
ADD64 = r"a64_(?:fpx_nat|fpx_hot|fpx|ff)_(?:add64_add64|sub64_sub64)"
TOFP = r"(?:a64_nat|recomp)_fixed_to_fp"
SUM = r"\{uint64_t _a=_[nm]\[\d\],_b=_[nm]\[\d\],_v=0;_v=%s\(c,_a,_b\);_r\[%d\]=%s_v;\}\s*"
HEAD32 = r"\{ uint32_t _n\[4\],_m\[4\],_r\[4\]=\{0\};memcpy\(_n,V,16\);memcpy\(_m,V,16\);\s*".replace("V", V)
HEAD64 = r"\{ uint64_t _n\[2\],_m\[2\],_r\[2\]=\{0\};memcpy\(_n,V,16\);memcpy\(_m,V,16\);\s*".replace("V", V)
LANES32 = r"((?:\{ uint32_t (?:_n\[4\],_m\[4\]|_a\[4\]),_r\[4\]=\{0\}; memcpy\([^\n]*\n?[^\n]*?)(?:_lane<%d;|_i<%d;)(?:(?!for\()[^\n])*?_r\[(?:_lane|_i)\]=\(uint32_t\)[^\n;]*; ?\}? ?)a64_vst16\((" + V + r"),_r\);"


def _rx(p):
    return re.compile(p)


# (each: what it is, the pattern, what it becomes. Every pattern holds the whole of what it relies on: that lanes not named are zero, that
# the value is a lane's bits. A text the kit writes otherwise is left as it is)
RULES = (
    # FMUL, FNMUL, FMADD family, FDIV
    ("arith32", _rx(r"(_v=" + OP32 + r"\(c,[^;\n]*\);\s*(?:_v\^=0x80000000ULL;\s*)?)a64_vset64\((" + V + r"),_v\);"), r"\1a64_vset32(\2,(uint32_t)_v);"),
    ("arith64", _rx(r"(_v=" + OP64 + r"\(c,[^;\n]*\);\s*(?:_v\^=0x8000000000000000ULL;\s*)?)a64_vset64\((" + V + r"),_v\);"), r"\1a64_vsetd(\2,_v);"),
    # FADD, FSUB, FADDP: one lane, two, four
    ("sum32", _rx("(" + HEAD32 + SUM % (ADD32, 0, r"\(uint32_t\)") + r")a64_vst16\((" + V + r"),_r\);"), r"\1a64_vset32(\2,_r[0]);"),
    ("sum32x2", _rx("(" + HEAD32 + "".join(SUM % (ADD32, i, r"\(uint32_t\)") for i in range(2)) + r")a64_vst16\((" + V + r"),_r\);"), r"\1a64_vset32x2(\2,_r[0],_r[1]);"),
    ("sum32x4", _rx("(" + HEAD32 + "".join(SUM % (ADD32, i, r"\(uint32_t\)") for i in range(4)) + r")a64_vst16\((" + V + r"),_r\);"), r"\1a64_vset32x4(\2,_r[0],_r[1],_r[2],_r[3]);"),
    ("sum64", _rx("(" + HEAD64 + SUM % (ADD64, 0, r"(?:\(uint64_t\))?") + r")a64_vst16\((" + V + r"),_r\);"), r"\1a64_vsetd(\2,_r[0]);"),
    # FMOV Sd, Sn / FNEG / FABS, and D (the value read into _r before the register is written)
    ("move32", _rx(r"(\{ float _a,_b,_r; [^\n]*?)a64_vset64\((" + V + r"),0\); memcpy\(&\2\[0\],&_r,4\);"), r"\1a64_vset32(\2,(uint32_t)recomp_fpx_fb(_r));"),
    ("move64", _rx(r"(\{ double _a,_b,_r; [^\n]*?)a64_vset64\((" + V + r"),0\); memcpy\(&\2\[0\],&_r,8\);"), r"\1a64_vsetd(\2,recomp_fpx_db(_r));"),
    # FMOV Sd / Dd from a general register: one store of the register, not a zero and then it
    ("from_gpr32", _rx(r"a64_vset64\((" + V + r"),0\); memcpy\(&\1\[0\],&(x\d+_|c->x\[\d+\]),4\);"), r"a64_vset64(\1,(uint32_t)\2);"),
    ("from_gpr64", _rx(r"a64_vset64\((" + V + r"),0\); memcpy\(&\1\[0\],&(x\d+_|c->x\[\d+\]),8\);"), r"a64_vset64(\1,\2);"),
    # SCVTF / UCVTF from a general register
    ("itof32", _rx(r"(\{ uint64_t _r=" + TOFP + r"\([^;\n]*?,32,(?:32|64),\d+,[01],c->fpcr,&c->fpsr\); )a64_vset64\((" + V + r"),0\); \2\[0\]=_r;"), r"\1a64_vset32(\2,(uint32_t)_r);"),
    ("itof64", _rx(r"(\{ uint64_t _r=" + TOFP + r"\([^;\n]*?,64,(?:32|64),\d+,[01],c->fpcr,&c->fpsr\); )a64_vset64\((" + V + r"),0\); \2\[0\]=_r;"), r"\1a64_vsetd(\2,_r);"),
    # FCSEL Sd
    ("fcsel32", _rx(r"(\{ uint64_t _r = [^;\n]*; _r &= 0xFFFFFFFFULL; )a64_vset64\((" + V + r"),_r\);"), r"\1a64_vset32(\2,(uint32_t)_r);"),
    # FSQRT and SCVTF / UCVTF of a vector register's lanes (the loop's bound is the number of lanes; the rest of _r is zero)
    ("lanes1", _rx(LANES32 % (1, 1)), r"\1a64_vset32(\2,_r[0]);"),
    ("lanes2", _rx(LANES32 % (2, 2)), r"\1a64_vset32x2(\2,_r[0],_r[1]);"),
    ("lanes4", _rx(LANES32 % (4, 4)), r"\1a64_vset32x4(\2,_r[0],_r[1],_r[2],_r[3]);"),
    # ZIP, UZP, TRN of 32-bit lanes
    ("zip2", _rx(r"(\{ uint32_t _a\[[24]\],_b\[[24]\],_r\[[24]\]; memcpy\(_a," + V + r",(?:8|16)\); memcpy\(_b," + V + r",(?:8|16)\); for\([^\n]*?\} )a64_vset_lo\((" + V + r"),_r,8\);"), r"\1a64_vset32x2(\2,_r[0],_r[1]);"),
    ("zip4", _rx(r"(\{ uint32_t _a\[4\],_b\[4\],_r\[4\]; memcpy\(_a," + V + r",16\); memcpy\(_b," + V + r",16\); for\([^\n]*?\} )a64_vset64\((" + V + r"),0\); a64_vst16\(\2,_r\);"), r"\1a64_vset32x4(\2,_r[0],_r[1],_r[2],_r[3]);"),
    # MOV Vd.<T>[i], Vn.<T>[j]; MOV Sd / Dd, Vn.<T>[i]
    ("ins", _rx(r"\{ uint8_t _s\[16\],_d\[16\]; memcpy\(_s,(" + V + r"),16\); memcpy\(_d,(" + V + r"),16\); memcpy\(_d\+(\d+),_s\+(\d+),([1248])\); a64_vst16\(\2,_d\); \}"), r"a64_vins(\2,\3,\1,\4,\5);"),
    ("lane", _rx(r"\{ uint8_t _s\[16\]; memcpy\(_s,(" + V + r"),16\); uint64_t _e=0; memcpy\(&_e,_s\+(\d+),([48])\); a64_vset64\((" + V + r"),_e\); \}"), r"a64_vlane(\4,\1,\2,\3);"),
    # STR Q / STUR Q / STP Q: one store
    ("str16", _rx(r"recomp_stp64(_sp)?\(c,(\([^;\n]*?\)(?:\+16)?),(" + V + r")\[0\],\3\[1\]\);"), r"a64_st16\1(c,\2,\3);"),
)
BITS = re.compile(r"a64_vset128\((" + V + r"),([^;\n]*)\);")
BIT_ARGS = re.compile(r"[()&|^~ ]|" + V + r"\[[01]\]")
LO = re.compile(r"(" + V + r")\[0\]")


def on():
    return os.environ.get("A64_SCALAR_FP", "1")[:1] != "0"


def _bits(m):
    """a64_vset128(d, f(lows), f(highs)) of bitwise operators alone: f of the whole registers"""
    args = m.group(2)
    if BIT_ARGS.sub("", args) != ",":
        return m.group(0)
    lo, hi = args.split(",")
    if LO.sub(r"\1[1]", lo) != hi or "[1]" in lo:
        return m.group(0)
    return "a64_vset_bits(%s,%s);" % (m.group(1), LO.sub(r"a64_vl(\1)", lo))


def edit(text, stats=None):
    """The written C of a file with the results of its scalar float ops, lane moves and 16-byte logic written from vector registers"""
    if not on():
        return text
    for name, rx, to in RULES:
        text, n = rx.subn(to, text)
        if stats is not None and n:
            stats["scalarfp " + name] = stats.get("scalarfp " + name, 0) + n
    count = [0]

    def sub(m):
        r = _bits(m)
        count[0] += r is not m.group(0) and r != m.group(0)
        return r
    text = BITS.sub(sub, text)
    if stats is not None and count[0]:
        stats["scalarfp bits"] = stats.get("scalarfp bits", 0) + count[0]
    return text


_installed = False


def install():
    """HEADER at the end of a64_fpx.h (after the kit's parts, recomp/fastvec.py's, vecfp's and fastfp's). Once, after theirs"""
    global _installed
    if _installed or not on():
        return
    _installed = True
    base_write = a64_lift.Lifter.write

    def write(self, out_dir, *args, **kwargs):
        r = base_write(self, out_dir, *args, **kwargs)
        with open(os.path.join(out_dir, "a64_fpx.h"), "a", newline="\n") as f:
            f.write(HEADER)
        return r
    a64_lift.Lifter.write = write
