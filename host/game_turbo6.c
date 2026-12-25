/* (2026-12-22, TURBO6) The game's frame without its waits for the GPU: what its lifted code asks of the renderer, at the places
   recomp/game_patches.py patch_turbo6 names. gpu/vk/console_order.h has the frame, gpu/vk/vk_replay.cpp ("console order", D1 and D2) the
   renderer's side. Everything here does what the game did where the renderer has it off (RX_VK_CO_NOWAIT=0, RX_VK_CO_LATE=0,
   RX_VK_CO_DEPTH_OLD=0, or no RX_VK_OVERLAP2=4).

   D1. At a frame's end the game's main thread runs what may change only while the GPU is idle (0x80441630), and reads some of the
   GPU's results of the frame before there, each a wait: that frame is still being drawn. Not read any more, but:
   - the visible counts of glows and flares (f_80354060: per object a slot a frame, read, turned into 0..1, set to zero): the
     object's slot of the frame before that, which is done; this one is read, and set to zero, a frame later;
   - the block the GPU gathers the sky's light in (f_80357060: 0x90 bytes, never read, reset each frame): reset on the GPU, in the
     commands of the frame that is about to go, where the game's own store would change it under the frame still being drawn;
   - the exposure's sums (f_80357060): the last finished frame's (MT1, vk_memory.cpp memory_meter_take); its third block as it is.
     (2026-12-23, TURBO10 / MT2: from their copies, not through the block itself: hos_co_sums_read, RX_VK_CO_METER=0: as before.)
   D2. The wait for the GPU, right after the main thread's signal until now, where the frame first writes what the GPU may still
   read: the actors' last update (f_83af59c0, f_82c43780: the per-draw blocks f_8050ee60 fills), the draw step (f_802eb020), the
   culling (f_800998a0).
   R4. The culling reads a block the GPU makes each frame (f_80365f00: depth and light of the view), of the frame before when the GPU
   is that far, else of the one before that. Which of the two it got changed from frame to frame with the GPU's timing; now it is
   always the older, whole one, as on a PC with the renderer on the submitting thread (HeyListen, frame-exchanges.md: 99.8 %). */
#include "hos.h"
#include "../gpu/vk/vk_api.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int64_t rx_co_hook(int what, uint64_t a, uint64_t b);   /* rx_backend.c */
int hos_nvn_main_thread(void);                          /* nvn_native.c */

/* 1: the main thread has signalled and still owes its wait (D2). Read at the head of a few lifted functions */
volatile int hos_co_owed __attribute__((aligned(64)));

static int co_mode(void) {
    static int mode = -1;
    int m = __atomic_load_n(&mode, __ATOMIC_RELAXED);
    if (__builtin_expect(m >= 0, 1)) return m;
    const int64_t v = rx_co_hook(CO_HOOK_MODE, 0, 0);
    if (v < 0) return 0;   /* (no renderer yet) */
    __atomic_store_n(&mode, (int)v, __ATOMIC_RELAXED);
    hos_log("co: the frame's end %s; the wait for the GPU %s; the culling's depth block %s (TURBO6)",
            v & 1 ? "without waits for its GPU results" : "waits for its GPU results",
            v & 2 ? "where the frame first writes what the GPU reads" : "right after the signal",
            v & 4 ? "always of the frame before last" : "the newest that is done");
    if (v & 8) hos_log("co: the exposure's sums read from their copies, apart from the block the GPU adds them up in (TURBO10, MT2)");
    if (v & 16) hos_log("co: the wait for the GPU over with the scene's last draw; the culling waits for the rest where it reads it (TURBO10, D5)");
    return (int)v;
}

/* ---- D2 ---- */
static uint32_t signals;   /* (the main thread's: one a frame, or a few) */
/* (nvnEventSignal, any thread) */
void hos_co_signalled(void) {
    const int m = co_mode();
    if (!m || !hos_nvn_main_thread()) return;
    __atomic_add_fetch(&signals, 1, __ATOMIC_RELAXED);
    if ((m & 2) && rx_co_hook(CO_HOOK_OWED, 0, 0) > 0) __atomic_store_n(&hos_co_owed, 1, __ATOMIC_RELEASE);
}
/* (the heads of the functions that write what the GPU may still read, while hos_co_owed) */
void hos_co_pay_at(int place) {
    rx_co_hook(CO_HOOK_PAY, (uint64_t)place, 0);
    __atomic_store_n(&hos_co_owed, 0, __ATOMIC_RELEASE);
}

/* ---- D1: the reads that go ---- */
/* (nvnMemoryPoolInvalidateMappedRange) whether the read this call is for no longer waits: its return address in the game */
int hos_co_quiet_read(uint64_t lr) {
    switch (lr) {
    case 0x80354174ULL:   /* a visible count (hos_co_count_take) */
    case 0x80357cc8ULL:   /* the sky light's block, before the reset (hos_co_reset_at) */
    case 0x80357d10ULL:   /* and after it */
    case 0x80357d58ULL:   /* the third sum: a mean over the last frames is made of it, and each sum is read once, now or a frame later */
        return co_mode() & 1;
    }
    return 0;
}

/* The slots of an object whose count the GPU had not written when it was read: read the next time. By the object's address. One not
   looked at for GONE signals may be another object by then, and the slot it left another's memory: forgotten, not read and not set to
   zero. One not looked at for OLD gives its place to a new object where there is no free one */
#define COUNTS 1024
#define COUNTS_NEAR 32
#define COUNTS_GONE 16
#define COUNTS_OLD 512
typedef struct {
    uint64_t object;   /* (0: free) */
    uint64_t slot;     /* (the slot left to be read, 0: none) */
    uint32_t last;     /* (the count last given, as its float's bits) */
    uint32_t used;     /* (signals, when it was last looked at) */
} count_left;
static count_left counts[COUNTS];
static __thread int left_as_it_is;
static count_left *count_of(uint64_t object) {
    const uint32_t now = __atomic_load_n(&signals, __ATOMIC_RELAXED);
    for (int tries = 0; tries < 4; tries++) {
        uint32_t h = (uint32_t)((object >> 4) * 0x9E3779B1u) >> 22, most = COUNTS_OLD;
        count_left *place = NULL;
        uint64_t was = 0;
        for (int i = 0; i < COUNTS_NEAR; i++, h = (h + 1) & (COUNTS - 1)) {
            count_left *o = &counts[h];
            const uint64_t have = __atomic_load_n(&o->object, __ATOMIC_ACQUIRE);
            const uint32_t age = now - __atomic_load_n(&o->used, __ATOMIC_RELAXED);
            if (have == object) {
                if (age > COUNTS_GONE) o->slot = 0, o->last = 0;
                __atomic_store_n(&o->used, now, __ATOMIC_RELAXED);
                return o;
            }
            if (!have) { place = o, was = 0; break; }
            if ((int32_t)age >= (int32_t)most) most = age, place = o, was = have;
        }
        if (!place) return NULL;   /* (all in use: read where it is, as it is) */
        __atomic_store_n(&place->used, now, __ATOMIC_RELAXED);   /* (first: nobody else takes it for an old one then) */
        if (__atomic_compare_exchange_n(&place->object, &was, object, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            place->slot = 0, place->last = 0;
            return place;
        }
    }
    return NULL;
}
static uint32_t word_at(uint64_t at) { uint32_t v; memcpy(&v, GP(at), 4); return v; }
static void zero_at(uint64_t at) { const uint32_t v = 0; memcpy(GP(at), &v, 4); }
static volatile long long st_counts, st_counts_late;
/* The count of object, whose slot of this frame is at at: the float's bits. Its slot's own when the GPU has written it; else the one
   left the last time, which it has by now, and this one is left until then (hos_co_count_left: not set to zero either) */
uint32_t hos_co_count_take(uint64_t at, uint64_t object) {
    left_as_it_is = 0;
    if (!(co_mode() & 1)) return word_at(at);
    count_left *o = count_of(object);
    const long long n = __atomic_add_fetch(&st_counts, 1, __ATOMIC_RELAXED);
    uint32_t v;
    if (!o || rx_co_hook(CO_HOOK_PENDING, at & ~63ULL, 64) <= 0) {
        v = word_at(at);
        if (o && o->slot) {   /* (the one left is older than this: gone past, and set to zero for the frame that uses it next) */
            if (o->slot != at) zero_at(o->slot);
            o->slot = 0;
        }
    } else {
        __atomic_add_fetch(&st_counts_late, 1, __ATOMIC_RELAXED);
        v = o->last;
        if (o->slot && o->slot != at) v = word_at(o->slot), zero_at(o->slot);
        o->slot = at, left_as_it_is = 1;
    }
    if (o) o->last = v;
    if (n % 60000 == 0)
        hos_log("co: %lld visible counts read, %lld of them a frame older than their slot's (D1)", n, st_counts_late);
    return v;
}
/* (and the zero the game stores after it: 1, not now) */
int hos_co_count_left(void) { return left_as_it_is; }

/* The sky light's block, at at, is about to be reset: where the game is to write it instead (at itself: there) */
static uint64_t reset_shadow;
static __thread uint64_t reset_real;
uint64_t hos_co_reset_at(uint64_t at) {
    reset_real = 0;
    if (!at || !(co_mode() & 1)) return at;
    uint64_t s = __atomic_load_n(&reset_shadow, __ATOMIC_ACQUIRE);
    if (!s) {
        s = hos_region_alloc(0x10000, 0x10000);
        if (!s) return at;
        memset(GP(s), 0, 0x1000);
        __atomic_store_n(&reset_shadow, s, __ATOMIC_RELEASE);
    }
    reset_real = at;
    return s;
}
/* (written) */
void hos_co_reset_done(void) {
    if (!reset_real) return;
    if (rx_co_hook(CO_HOOK_RESET, reset_real, reset_shadow) <= 0) memcpy(GP(reset_real), GP(reset_shadow), CO_RESET_BYTES);
    reset_real = 0;
}

/* ---- MT2 (2026-12-23, TURBO10): the exposure's sums ---- */
/* f_80357060 reads two blocks a program of the GPU has added a frame's light up in, and sets the sums back to zero for the next one. The renderer clears them
   itself before each program and keeps a copy of each frame's (gpu/vk/vk_memory.cpp memory_meter_take_at): the game is given those, in a place of its own, and
   its zero goes there too. A sum is among 16 bytes; 0: no place left for one more block.
   (2026-12-24, TURBO11 / MT3) Where the GPU has no new sums yet the place held the game's own zeros: it took a frame with no light at all into the average it makes
   the exposure of, and the whole picture stepped by 5-20 % for as long as that one counted, about once a second (743 of 40,000 reads: the flashing). It is given
   the last ones again.
   (2026-12-24, TURBO11.1 / MT4) The flash after a town's gate (vk_draw.cpp meter_key): a program the renderer did not know added a block's sums up, the game's
   zeros for them went to the place here, and once the last copy was gone the game read those of 64 frames in one go where they lay. The renderer knows all the
   programs now; and a block whose copies stop coming for SUMS_AGAIN looks (none more than one or two with the GPU merely late) is the game's own again, what
   lies there set back to zero first: no read finds more than was added since the last zero, and where nothing is measured it finds none, as on the console */
#define SUMS 32
#define SUMS_AGAIN 8
typedef struct {
    uint64_t at;     /* (the 16 bytes in the game's memory, 0: free) */
    int from;        /* (this frame's: 0 not read yet, 1 from its place here, 2 from the game's memory) */
    int again;       /* (MT3: how often the last ones may still be given again, 0: there are none) */
    int apart;       /* (MT4: the game's zeros go to the place here: what lies in its memory is not what was added since the last one) */
    uint32_t last[4];
} sums_block;
static sums_block sums[SUMS];
static uint64_t sums_places;
static sums_block *sums_of(uint64_t at) {
    if (!at || !(co_mode() & 8)) return NULL;
    if (!__atomic_load_n(&sums_places, __ATOMIC_ACQUIRE)) {
        const uint64_t s = hos_region_alloc(0x10000, 0x10000);
        uint64_t none = 0;
        if (!s) return NULL;
        memset(GP(s), 0, 0x1000);
        __atomic_compare_exchange_n(&sums_places, &none, s, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    for (int i = 0; i < SUMS; i++) {
        uint64_t was = __atomic_load_n(&sums[i].at, __ATOMIC_ACQUIRE);
        if (was == at || (!was && (__atomic_compare_exchange_n(&sums[i].at, &was, at, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || was == at))) return &sums[i];
    }
    return NULL;
}
static uint64_t sums_place(const sums_block *b) { return sums_places + (uint64_t)(b - sums) * 64; }
static volatile long long st_sums, st_sums_again, st_sums_back;
static void sums_take(sums_block *b, uint64_t at) {
    uint32_t w[4];
    const int64_t r = rx_co_hook(CO_HOOK_METER, at, (uint64_t)(uintptr_t)w);
    if (r > 0) {
        memcpy(b->last, w, sizeof w), b->again = SUMS_AGAIN, b->apart = 1;
    } else if (!r && b->again > 0) {
        b->again--;   /* (MT3) */
        __atomic_add_fetch(&st_sums_again, 1, __ATOMIC_RELAXED);
    } else {   /* (where they lie: a block's first time, or no copies of it any more) */
        if (b->apart) {
            memset(GP(b->at), 0, sizeof b->last), b->apart = 0;   /* (MT4) */
            const long long n = __atomic_add_fetch(&st_sums_back, 1, __ATOMIC_RELAXED);
            if (n <= 8 || n % 256 == 0) hos_log("co: no new sums of the exposure in the block at %llx for a while: the game's own again, %lld times so far (MT4)", (unsigned long long)b->at, n);
        }
        if (r < 0) memcpy(b->last, GP(b->at), sizeof b->last), b->again = SUMS_AGAIN;
        b->from = 2;
        return;
    }
    memcpy(GP(sums_place(b)), b->last, sizeof b->last);
    b->from = 1;
    const long long n = __atomic_add_fetch(&st_sums, 1, __ATOMIC_RELAXED);
    if (n == 100 || n % 40000 == 0) hos_log("co: %lld sums of the exposure read apart, %lld times there was no new one: the last again (MT2, MT3)", n, st_sums_again);
}
/* where the game reads a sum it has at at, and where it sets the 16 bytes (or the one word) there back to zero */
uint64_t hos_co_sums_read(uint64_t at) {
    sums_block *b = sums_of(at & ~15ULL);
    if (!b) return at;
    sums_take(b, at);
    return b->from == 1 ? sums_place(b) + (at & 15) : at;
}
uint64_t hos_co_sums_zero(uint64_t at) {
    sums_block *b = sums_of(at & ~15ULL);
    if (!b) return at;
    if (!b->from) sums_take(b, at);   /* (zeroed without a look, as the game does in some frames: gone all the same) */
    const int from = b->from;
    b->from = 0;
    return from == 1 ? sums_place(b) + (at & 15) : at;
}

/* ---- R4: the culling's block of the view's depth ---- */
/* f_80365f00 has two of them, by frame: it takes the one the frame before made (taken: its stamp is that frame's), else the one before
   that. Whether it takes the first. x19: the view's object, x21: the first block, x9: the stamp it must have */
int hos_game_light_late(uint32_t stamp, uint32_t want);   /* game_light_stamp.c */
int hos_co_depth_pick(Ctx *c, int taken) {
    static struct { uint64_t object, block; } seen[64];
    static volatile long long n, older;
    const uint64_t object = c->x[19], block = c->x[21];
    const uint32_t stamp = (uint32_t)c->x[8], want = (uint32_t)c->x[9];
    if (!(co_mode() & 4)) return taken ? taken : hos_game_light_late(stamp, want);
    const uint32_t h = (uint32_t)((object >> 5) * 0x9E3779B1u) >> 26;
    /* (one thread has a view at a time; two views on one entry: the other block is not known then, and the game's own choice stands) */
    const uint64_t other = seen[h].object == object ? seen[h].block : 0;
    seen[h].object = object, seen[h].block = block;
    const long long k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    /* (2026-12-23, TURBO10 / D5) The frame before last writes the other one with its very last dispatch, and the wait D2 moved is over before that now: here, where
       the block is read, the rest of that frame is waited for. (hos_vcore_away in rx_co_hook: only a wait that is one gives the core up) */
    if (co_mode() & 16) rx_co_hook(CO_HOOK_WHOLE, block, other);
    int use = taken ? taken : hos_game_light_late(stamp, want);
    if (taken && other && other != block && word_at(other + 0x1540) == want - 1) {
        use = 0;   /* (the other block is of the frame before last, whole: the game's second choice) */
        __atomic_add_fetch(&older, 1, __ATOMIC_RELAXED);
    }
    if (k % 20000 == 0) hos_log("co: the culling's depth block: %lld reads, %lld of them of the frame before last instead of the one just made (R4)", k, older);
    return use;
}
