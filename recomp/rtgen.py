"""a64-kit's guest model (rt/a64.h, rt/a64_rt.c) with a 64-bit guest window, written next to the lifted code.

a64-kit maps all guest memory below 4 GB (`A64_MEM + (uint32_t)addr`): its own loader picks every address. MKW
does not fit: a 39-bit address space, ~9.5 GiB of planned memory on the 12 GB layout, 2x 5.7 GiB sparse GPU
regions. With A64_ADDR64 (defined by the generated header) an access is `A64_MEM + addr` over a reservation of the
whole 39-bit space (Eden's fastmem arena, or our own), and lookups of code addresses refuse anything above 4 GB
instead of truncating it (code always lies below: Eden loads it at 0x80000000).

It also adds the interrupt flag and A64_POLL that recomp/poll.py's loop-header polls use.

The changes are text substitutions on the vendored files, each required to match exactly once, so a refreshed
a64-kit that moved these lines fails here loudly instead of silently keeping the 32-bit window.
"""
import os

import kit

POLL_DECL = r"""
/* (recomp/poll.py) loop back-edge interrupt polls: A64_POLLING builds clear c->poll and call a64_poll_cur, the backend's,
   when it is set. The call is handed nothing on purpose: the context parameter is noescape (A64_NOESC) and never
   captured, so a call with no pointer argument cannot touch *c, and the compiler keeps guest registers in host registers
   across the loop. (a64_poll(c), the old form, made every loop body reload and store them: a call that takes c may change
   any of it.) The poll sits before the backward goto, after the body's stores: at the loop header, a call C cannot mark
   as returning (LLVM's willreturn) left the stores after it not guaranteed to execute, and nothing was promoted.
   a64_poll_cur finds the thread's context itself (host/mkw_glue.c, hos_ctx). A64_POLL_CTX keeps the old form for the
   emulator-hosted DLL (recomp/rt/eden_shim.c), whose host's poll takes the context. */
void a64_poll(Ctx *A64_NOESC c);
void a64_poll_cur(void);
#if defined(A64_POLLING) && defined(A64_POLL_CTX)
#define A64_POLL(c) do { if (__builtin_expect(__atomic_load_n(&(c)->poll, __ATOMIC_RELAXED) != 0, 0)) a64_poll(c); } while (0)
#elif defined(A64_POLLING)
#define A64_POLL(c) do { if (__builtin_expect(__atomic_load_n(&(c)->poll, __ATOMIC_RELAXED) != 0, 0)) { \
    __atomic_store_n(&(c)->poll, 0, __ATOMIC_RELAXED); a64_poll_cur(); } } while (0)
#else
#define A64_POLL(c) ((void)0)
#endif"""

ADDR64 = r"""#ifndef A64_ADDR64
#define A64_ADDR64 1   /* (recomp/rtgen.py: 64-bit guest window) */
#endif
#if A64_ADDR64
#define A64_PTR(a) (A64_MEM + (uint64_t)(a))
#ifdef __PROSPERO__
#define A64_DIRTY_PAGES (1ull << 24)   /* (2026-12-23, TURBO10 / MK2) the console's guest window is 64 GB (host/hos.h HOS_GUEST_SPACE): 126 MB less of static memory */
#else
#define A64_DIRTY_PAGES (1ull << 27)   /* (recomp/rtgen.py) A64_WRITE_TRACK: a mark per 4 KB page of the 512 GB window */
#endif
#else
#define A64_DIRTY_PAGES (1ull << 20)
#define A64_PTR(a) (A64_MEM + (uint32_t)(a))
#endif"""

RET_MISMATCH = ("void a64_ret_mismatch(Ctx *A64_NOESC c, uint64_t pc);         "
                "/* RET to something other than the caller (debug builds) */")
THREAD = "    void *thread;               /* the OS layer's thread object */\n} GuestContext;"
LOOKUP = "    uint32_t a = (uint32_t)addr, lo = 0, hi = a64_fn_count;"
# (the soft write watch's table at the window's size, the address masked into it: a stray pointer marks a wrong
# page, never memory past the table)
MARK_NATIVE = r"""extern uint8_t a64_dirty[1u << 20];
/* (Tried 2026-10-21: reading a mark first and writing it only when clear, against cache lines moving between cores:
   game threads +1.1 ms a frame, the code 18 MB bigger. Not kept.) */
#define A64_MARK(a, n) (__atomic_store_n(&a64_dirty[(uint32_t)(a) >> 12], 1, __ATOMIC_RELEASE), \
                        __atomic_store_n(&a64_dirty[(uint32_t)((a) + (n) - 1) >> 12], 1, __ATOMIC_RELEASE))"""
MARK_NATIVE_64 = r"""/* (2026-12-23, TURBO10 / MK2; the idea is Longshot 4.3.0's) The marks' summary: a byte for each group of 256 pages, behind the marks. The renderer read every mark of the
   GPU's 4.8 GB, 1.2 MB of them, at each of a frame's six submits, on the main thread for half of them (0.34 ms a frame, and as much of the cores' shared cache turned over);
   now it reads the marks of the groups whose byte is set. A store sets its first page's group's byte after its marks. It spans 4 KB at most, so a group's byte answers for
   its 256 pages and the one after them (host/rx_backend.c collect_sum has the rest of the rule).
   The byte is looked at first and written only while it is 0: every thread that writes for the GPU shares it, and a line written by all of them would go round between the
   cores at every store. The look may run ahead of the marks still on their way out of the core (the only order x86 does not keep), and find the byte set that a collection
   is clearing just then: the collection looks at such a group once more (collect_sum). A64_SUM_PLAIN (the code outside the hot list): written each time, smaller */
#define A64_SUM_SHIFT 8
#define A64_DIRTY_BYTES (A64_DIRTY_PAGES + (A64_DIRTY_PAGES >> A64_SUM_SHIFT))
#define A64_SUM_AT(page) (A64_DIRTY_PAGES + ((page) >> A64_SUM_SHIFT))
extern uint8_t a64_dirty[A64_DIRTY_BYTES];
/* (Tried 2026-10-21: reading a mark first and writing it only when clear, against cache lines moving between cores:
   game threads +1.1 ms a frame, the code 18 MB bigger. Not kept.) */
#define A64_DIRTY_AT(a) (((uint64_t)(a) >> 12) & (A64_DIRTY_PAGES - 1))
#if defined(A64_MARK_BITMAP)
/* (longshot #1617, ps5/build.py RX_MARK_BITMAP: host/mark_bitmap.c) only a store that starts on a GPU page marks: a bit per page
   the host sets when a GPU mapping is made, and for the page before it too, so that a store crossing into a mapping from the
   page before is caught by its first byte; read-only on the store path */
extern uint8_t a64_gpu_pages[A64_DIRTY_PAGES / 8];
#define A64_GPU_PAGE(a) ((a64_gpu_pages[A64_DIRTY_AT(a) >> 3] >> (A64_DIRTY_AT(a) & 7)) & 1)
#define A64_MARK(a, n) (__builtin_expect(A64_GPU_PAGE(a), 0) ? a64_mark_pages((a), (n)) : (void)0)
#else
#define A64_MARK(a, n) a64_mark_pages((a), (n))
#endif
A64_INLINE void a64_mark_pages(uint64_t a, uint64_t n) {
    const uint64_t p = A64_DIRTY_AT(a);
    __atomic_store_n(&a64_dirty[p], 1, __ATOMIC_RELEASE);
    __atomic_store_n(&a64_dirty[A64_DIRTY_AT(a + n - 1)], 1, __ATOMIC_RELEASE);
#if !defined(A64_SUM_PLAIN)
    __atomic_signal_fence(__ATOMIC_SEQ_CST);   /* (the compiler keeps the look behind the marks) */
    if (!__atomic_load_n(&a64_dirty[A64_SUM_AT(p)], __ATOMIC_RELAXED))
#endif
        __atomic_store_n(&a64_dirty[A64_SUM_AT(p)], 1, __ATOMIC_RELEASE);
}"""

# (2026-12-23, TURBO10 / NP1) The small functions of these headers are in every line of the lifted code: a build that counts for a profile counted each load, store and float
# of the game, by counters all its threads share. A hot piece came to five times its size and took four times as long to compile, and what was recorded was mostly
# that. Their few branches say themselves which way they go, so they are neither counted nor looked up in a profile; the game's own functions are
GUARD = "#ifndef A64_H\n#define A64_H\n"
GUARD_NP = GUARD + ("#ifdef __clang__   /* (NP1: recomp/rtgen.py) */\n"
                    "#pragma clang attribute push(__attribute__((no_profile_instrument_function)), apply_to = function)\n#endif\n")
LAST = "#define recomp_barrier a64_i_barrier\n#endif\n"
LAST_NP = LAST + "#ifdef __clang__\n#pragma clang attribute pop\n#endif\n"

SUBST = {
    "a64.h": [
        (GUARD, GUARD_NP),
        (LAST, LAST_NP),
        (THREAD, THREAD.replace("\n} GuestContext;", "\n    uint32_t poll;              "
                                "/* (recomp/rtgen.py) interrupt request: A64_POLL clears it and calls a64_poll_cur when set */\n} GuestContext;")),
        (RET_MISMATCH, RET_MISMATCH + POLL_DECL),
        ("#define A64_PTR(a) (A64_MEM + (uint32_t)(a))", ADDR64),
        (MARK_NATIVE, MARK_NATIVE_64),
    ],
    "a64_rt.c": [
        (LOOKUP, "#if A64_ADDR64\n    if (addr >> 32) return NULL;   /* (code lies below 4 GB: never a truncated match) */\n"
                 "#endif\n" + LOOKUP),
        ("uint8_t a64_dirty[1u << 20];", "uint8_t a64_dirty[A64_DIRTY_BYTES] __attribute__((aligned(64)));"),
    ],
}


def write(out_dir):
    os.makedirs(out_dir, exist_ok=True)
    for name, subs in SUBST.items():
        text = open(os.path.join(kit.KIT, "rt", name), encoding="utf-8").read()
        for old, new in subs:
            n = text.count(old)
            if n != 1:
                raise SystemExit("rtgen: %r found %d times in a64-kit rt/%s (expected once): update recomp/rtgen.py"
                                 % (old[:60], n, name))
            text = text.replace(old, new)
        head = "/* Generated by mkw-recomp recomp/rtgen.py from a64-kit rt/%s (64-bit guest window). Do not edit. */\n" % name
        with open(os.path.join(out_dir, name), "w", newline="\n", encoding="utf-8") as f:
            f.write(head + text)
    return out_dir
