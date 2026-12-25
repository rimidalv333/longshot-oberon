/* (longshot) The neighbouring map the OptimizeChangeBank thread preloads, kept while the game's choice only flickers: the
   lifted f_832b9880 hands its choice to hos_game_ocb_pick before it asks for the unit and lets the others go
   (recomp/game_patches.py patch_ocb_hold); host/game_ocb_hold.h has why and the rule.
   HOS_OCB_HOLD_MS=<ms>: a new choice is taken once it has stayed the choice that long (OCB_HOLD_DEFAULT_MS with no switch);
   0, a negative number or off: the game's own choice at every frame. Another build than the one the manager's layout
   comes from (OCB_BUILD): the game's own too. */
#include "hos.h"
#include "game_ocb_hold.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#define OCB_HOLD_DEFAULT_MS 2000
#define OCB_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   /* (main's build id: recomp/game_patches.py LIFE_BUILD_ID) */

static GameOcbHold hold = GAME_OCB_HOLD_INIT;
static SRWLOCK hold_lock = SRWLOCK_INIT;   /* (one manager, updated once a frame; this does not rely on it) */
static int hold_read;                      /* (the switch and the build read, under hold_lock) */
static int64_t hold_ns;                    /* (0: the game's own choice; never below 0) */
static long long calls;                    /* (under hold_lock: updates seen, for the log's counts) */

static uint64_t guest_load(void *ctx, uint64_t addr, int size) {
    Ctx *c = (Ctx *)ctx;
    return size == 1 ? recomp_load8(c, addr) : size == 4 ? recomp_load32(c, addr) : recomp_load64(c, addr);
}

/* chosen: the update's unit (x21, its low 32 bits; bit 31: none); mgr: the manager (x19). The unit it goes on with */
uint64_t hos_game_ocb_pick(Ctx *c, uint64_t mgr, uint64_t chosen) {
    const int want = (int)(uint32_t)chosen;
    AcquireSRWLockExclusive(&hold_lock);
    if (!hold_read) {
        hold_read = 1;
        hold_ns = game_ocb_hold_ms(getenv("HOS_OCB_HOLD_MS"), OCB_HOLD_DEFAULT_MS) * 1000000;
        if (hold_ns > 0 && strcmp(hos_main_build_id, OCB_BUILD) != 0) {
            hos_log("ocb: build %.8s is not the one the preload manager's layout comes from (%.8s): the game's own choice",
                    hos_main_build_id, OCB_BUILD);
            hold_ns = 0;
        } else if (hold_ns > 0)
            hos_log("ocb: a new neighbour to preload is taken once it stays the choice %lld ms (HOS_OCB_HOLD_MS; 0: the "
                    "game's own at every frame)", (long long)(hold_ns / 1000000));
        else
            hos_log("ocb: off (HOS_OCB_HOLD_MS): the game's own choice of a neighbour to preload at every frame");
    }
    int out = want;
    /* (2026-12-01, OCB1, upstream Longshot #2900, merged 2026-11-30: "the game preloads no neighbouring map during play")
       HOS_OCB_PRELOAD=0 (opt-in here until a console run): the update's automatic choice is none: no neighbouring map is
       preloaded, the one asked for before is let go, and an area loads when it is entered, behind its fade. Every preloaded
       map is copied for the renderer and its textures converted, and its loaders take the game's cores: on the base PS5 the
       memory it holds and the work it does while walking. A direct request (+0x28) and a manager laid out otherwise keep the
       game's own choice. Upstream's measured cost: an area's black screen up to ~0.4 s longer */
    static int preload = -1;
    if (preload < 0) {
        const char *e = getenv("HOS_OCB_PRELOAD");
        preload = !(e && e[0] == '0' && !e[1]);
        if (!preload) hos_log("ocb: no neighbouring map preloaded during play; an area loads behind its fade (OCB1, HOS_OCB_PRELOAD=0)");
    }
    if (!preload && game_ocb_layout(guest_load, c, mgr) && !(guest_load(c, mgr + OCB_DIRECT, 1) & 1)) {
        ReleaseSRWLockExclusive(&hold_lock);
        return (uint64_t)0x80000000u;   /* (bit 31: none) */
    }
    if (hold_ns > 0) {
        const long long refused = hold.refused;
        /* (2026-11-23, HOS_OCB_HOLD_BACK: ReLink 0.7.9.4's rule, only a flip back to the map just let go is held; =0: every
           other choice held, as before) */
        static int back = -1;
        if (back < 0) {
            const char *e = getenv("HOS_OCB_HOLD_BACK");
            back = !(e && e[0] == '0' && !e[1]);
            hos_log("ocb: %s (HOS_OCB_HOLD_BACK)", back ? "only a return to the neighbour just let go is held; a new one is "
                    "preloaded at once" : "every new neighbour is held, as before");
        }
        out = back ? game_ocb_step_back(&hold, guest_load, c, mgr, want, hold_ns, hos_now_ns())
                   : game_ocb_step(&hold, guest_load, c, mgr, want, hold_ns, hos_now_ns());
        if (hold.refused != refused && !refused)
            hos_log("ocb: the preload manager at 0x%llx is not laid out as host/game_ocb_hold.h knows it: the game's own "
                    "choice at each such update", (unsigned long long)mgr);
        if (++calls % 3600 == 0)
            hos_log("ocb: %lld choices of another neighbour held back, %lld taken, %lld updates refused, %lld new neighbours "
                    "taken at once, in %lld updates", hold.held_back, hold.taken, hold.refused, hold.new_at_once, calls);
    }
    ReleaseSRWLockExclusive(&hold_lock);
    return out == want ? chosen : (uint64_t)(uint32_t)out;
}
