/* (Longshot #1929, #1948, #1977, #2038, #2168, from nightly-797-90fae88c, host/game_sprint.c unchanged but for this note;
   ported 2026-11-24) On the PS5 there is no Controls tab row: Sprint is the DualSense's L3, on unless HOS_SPRINT=0, and its
   Toggle is on unless HOS_SPRINT_TOGGLE=0 (both in longshot_env.txt; host/nn_hid.c reads them). With Sprint on, L3 is
   Sprint's: a press that begins outside gameplay (a conversation: it hides the text box) still goes to the game as LS.

   Sprint (upstream: the Controls tab's Sprint row, the Controls page's Sprint line and its Toggle; host/nn_hid.c reads
   them): the hero sprints while his input flags hold the dash input (bit 4 of the word at *(the hero +0x50)), the flag the game sets
   itself for the run that follows a roll. Two places load those flags (recomp/game_patches.py patch_sprint_hero and
   patch_sprint_stance): the hero's movement update, f_804caa80 at 0x804ce798, for the sprint's start and keep tests, and the
   stance and camera update, f_80c225d0 at 0x80c27f3c. Right after each load they call hos_sprint_hero and
   hos_sprint_stance below, which OR the bit in while Sprint is on, so the game's own sprint runs: its speed, animation,
   camera and every rule that ends it. A is never touched: the player's own A (a roll, talking, opening, picking up) is
   theirs whether Sprint runs or not.

   Toggle off: the hero sprints while Sprint's key or button is held.
   Toggle on (the default; its rules as Hotoni's sprint mod describes them): a press starts the sprint, the next press or
   the hero's state ends it. A toggled sprint goes on through jumps, slides, rolls and landings (a roll keeps it, and it goes on
   when the roll ends) and ends when the hero's state is anything else (an attack, Z-targeting, an item, talking, swimming,
   climbing, a ledge, the horse, a cutscene), when ZL is held, or after WAIT_STOP_FRAMES 60 Hz frames standing still
   (WAIT_START_FRAMES after a press made while standing, before the hero has moved), at any frame rate. It is the hero's state's to
   end, not the input's: Insert open and the focus lost hold it as it is (SPRINT_AWAY), the game's pause and its panel too
   (their screen updates signal that they are open), and a load, which stops the hero's update; back, the hero has
   WAIT_START_FRAMES to move again, as after a press. A turn, a U-turn too, keeps it.

   A press counts for Sprint only when it begins in gameplay: the hero updated within GAMEPLAY_POLLS reads and no event (a
   conversation, a cutscene) running. The hero's update goes on during a conversation, where the left stick's press hides the
   text box; Sprint has that press when its row is on (gpu/vk/menu/sprint.cpp moves it from LS), so a press of it that
   begins outside gameplay is handed to the game as LS for as long as it is held, and starts no sprint.

   The hero's state: the id at [[[[the hero +0x18] +0x270] +0x188] +0x1c0] +0x28 (+0x4c when that reads 0x11a, a state that wraps
   another), the same field the movement update compares with 1 (Walk) at 0x804ced50 before the game starts a sprint. */
#include "hos.h"
#include <stdint.h>
#include <string.h>

int hos_mem_region(uint64_t addr, uint64_t size);
extern volatile uint32_t hos_frame_seconds_bits;   /* host/nn_vi.c: the frame's seconds above a cap of 60, else 0 */

#define BIT_LS (1ull << 4)   /* (host/nn_hid.c's B_LS and B_ZL) */
#define BIT_ZL (1ull << 8)

enum { SPRINT_BLOCKED = 1, SPRINT_AWAY = 2, SPRINT_PAUSE = 4 };   /* (hos_sprint_input's blocked; host/nn_hid.c's) */

#define DASH_INPUT 0x10u
#define HERO_CLASS 0x84b6dfc0ull      /* The hero's actor class */
#define ACTOR_MGR 0x84c9e0d0ull       /* the pointer to the actor manager pointer */
#define ACTOR_MGR_CLASS 0x84bffe68ull
#define CONTROLLED_CLASS 0x84b69698ull
#define EVENT_MGR 0x84c9e090ull       /* the pointer to the event manager pointer */
#define GAMEPLAY_POLLS 8              /* a press is Sprint's while the hero's update ran within this many reads */
/* Standing still this long ends a toggled sprint that has moved, or this long after a press while standing, which has not
   moved yet. In 60 Hz frames: above 60 fps the hero updates once a rendered frame, each step worth the frame's time, so counting
   updates would end the sprint on any short stop at 240 fps (four updates are 17 ms there). */
#define WAIT_STOP_FRAMES 4.0
#define WAIT_START_FRAMES 90.0
/* The hero in Walk below this speed across the ground (metres a second) for STILL_WALK_FRAMES 60 Hz frames stands still (then
   WAIT_STOP_FRAMES more end the sprint): held against a wall, or with a stick resting a little off its centre, Walk never
   becomes Wait. A run is 4.5 (child) to 5.3, a walk at the Walk key's 45% about 2. A U-turn stands the hero still in Walk for
   about 6 frames before he runs back: a turn keeps the sprint. His position: x, y, z floats at +0x31c in the actor at
   the hero +0x18 (host/game_state_tap.c's). */
#define STILL_SPEED 0.5
#define STILL_WALK_FRAMES 16.0
/* Allow the game's pause or panel time to open after Plus or Minus. */
#define PAUSE_OPEN_FRAMES 30.0
#define HERO_POS 0x31c

/* What the hero's state does to a sprint: MOVE and KEEP keep it, WAIT ends it after a few frames, STOP ends it at once. A state
   not listed stops it too. The ids are the game's state table's (its names in the comments). */
enum { MOVE, KEEP, WAIT, STOP };
enum { ID_WALK = 1 };
static const struct { int32_t id; uint8_t kind; } states[] = {
    {ID_WALK, MOVE},  /* Walk (also running; standing still in it is WAIT: state_kind) */
    {13, MOVE},    /* Jump */
    {32, MOVE},    /* Land */
    {33, MOVE},    /* Fall */
    {68, MOVE},    /* Clamber */
    {253, KEEP},   /* StepOn */
    {35, KEEP},    /* Slide */
    {36, KEEP},    /* SlideLand */
    {99, KEEP},    /* Rolling: a roll keeps a toggled sprint, which goes on when it ends */
    {21, KEEP},    /* TurnAround: a turn keeps it (a U-turn in Walk stands him still a few frames: STILL_WALK_FRAMES) */
    {22, KEEP},    /* Turn */
    {188, KEEP},   /* QuickTurn */
    {40, WAIT},    /* Wait */
};

/* hos_sprint_input (the controllers' reads) -> hos_sprint_step (the hero's update) */
static volatile int enabled;        /* the Sprint row on */
static volatile int toggled;        /* the Toggle on */
static volatile int pressed;        /* a press of Sprint's since the hero's last update */
static volatile int reset_pending;  /* a toggled sprint ends at the hero's next update */
static volatile int held;           /* Sprint held at the last read */
static volatile int latched;        /* the press now held began in gameplay: Sprint's */
static volatile int zl_held;        /* ZL (targeting) held at the last read */
static volatile int polls = GAMEPLAY_POLLS;   /* reads since the hero's last update (none yet: not gameplay) */
static volatile int active;         /* the sprint is on: the dash input goes in */
static volatile int holding;        /* toggled, Insert open or the focus lost: the sprint held as it is */
static volatile int pause_pressed;  /* toggled, Plus or Minus pressed since the hero's last update */
static int paused;                 /* hos_sprint_step only: the menu was open at the last update */
static double pause_wait;          /* hos_sprint_step only: 60 Hz frames left for the menu to open */
static int moved;                   /* hos_sprint_step only: the sprint has moved since it started */
static double wait_frames;          /* hos_sprint_step only: 60 Hz frames stood still */

#define LOAD(p) __atomic_load_n(&(p), __ATOMIC_RELAXED)
#define STORE(p, v) __atomic_store_n(&(p), (v), __ATOMIC_RELAXED)

/* 60 Hz frames one update of the hero is worth: the frame's time above a cap of 60, else 1 */
static double frame_step_frames(void) {
    const uint32_t bits = __atomic_load_n(&hos_frame_seconds_bits, __ATOMIC_RELAXED);
    if (!bits) return 1.0;
    float secs;
    memcpy(&secs, &bits, 4);
    return secs > 0.0f ? secs * 60.0 : 1.0;
}

/* Guest reads through the hero's pointers: a stale pointer in the chain reads 0 instead of faulting. */
static uint64_t rd64(uint64_t a) { return a && hos_mem_region(a, 8) ? G64(a) : 0; }
static int32_t rd32(uint64_t a) { return a && hos_mem_region(a, 4) ? (int32_t)G32(a) : 0; }

/* 1 when hero is the hero the player controls. The hero's class has one more instance the player does not control: the game's
   actor manager names the controlled one at +0x470, whose +0x18 must be the hero's own +0x18. */
static int is_hero(uint64_t hero) {
    if (!hero || rd64(hero) != g_module_base + HERO_CLASS) return 0;
    const uint64_t mgr = rd64(rd64(g_module_base + ACTOR_MGR));
    if (!mgr || rd64(mgr) != g_module_base + ACTOR_MGR_CLASS) return 0;
    const uint64_t ctl = rd64(mgr + 0x470);
    if (!ctl || rd64(ctl) != g_module_base + CONTROLLED_CLASS) return 0;
    const uint64_t actor = rd64(ctl + 0x18);
    return actor && actor == rd64(hero + 0x18);
}

/* An event (a conversation, a cutscene) is running: the event manager has an active event at +0x68, the field the game's
   SeqQueryIsEventRunning reads. */
static int event_running(void) {
    const uint64_t m = rd64(rd64(g_module_base + EVENT_MGR));
    return m && rd64(m + 0x68);
}

/* 1 when the hero has stood still for STILL_WALK_FRAMES. after: there is no last place to compare with. */
static int stood_still(uint64_t hero, int after) {
    static float last_x, last_z;
    static int have;
    static double still_for;
    const uint64_t a = rd64(hero + 0x18);
    if (!a || !hos_mem_region(a + HERO_POS, 12)) return have = 0, still_for = 0, 0;
    const uint32_t bx = G32(a + HERO_POS), bz = G32(a + HERO_POS + 8);
    float x, z;
    memcpy(&x, &bx, 4), memcpy(&z, &bz, 4);
    const double step = frame_step_frames(), reach = STILL_SPEED * step / 60.0;
    const double dx = (double)x - last_x, dz = (double)z - last_z;
    still_for = have && !after && dx * dx + dz * dz < reach * reach ? still_for + step : 0;
    last_x = x, last_z = z, have = 1;
    return still_for > STILL_WALK_FRAMES;
}

static volatile int32_t state_id = -1;   /* The hero's state at his last update (-1: none read), for the log */

/* A toggled sprint started or ended, and why: one log line each (rare: a press, a stop, another action) */
static void said(int on, const char *why) {
    hos_log("input: a toggled sprint %s: %s (the hero's state %d)", on ? "starts" : "ends", why, (int)LOAD(state_id));
}

/* What the hero's state does to a sprint this update: Walk without moving is standing (WAIT). */
static int state_kind(uint64_t hero, int after) {
    uint64_t p = rd64(hero + 0x18);
    if (p) p = rd64(p + 0x270);
    if (p) p = rd64(p + 0x188);
    if (p) p = rd64(p + 0x1c0);
    const int still = stood_still(hero, after);
    STORE(state_id, -1);
    if (!p) return STOP;
    int32_t id = rd32(p + 0x28);
    if (id == 0x11a) id = rd32(p + 0x4c);
    STORE(state_id, id);
    for (size_t i = 0; i < sizeof states / sizeof *states; i++)
        if (states[i].id == id) return id == ID_WALK && still ? WAIT : states[i].kind;
    return STOP;
}

/* host/nn_hid.c npad_states, the game's thread: each read of the controllers. buttons: what the game gets; on: the Sprint
   row; down: Sprint's key, gamepad input or a test run's SPRINT held; l3: that gamepad input is the left stick's press;
   toggle: Sprint's Toggle; reset: a toggled sprint ends (the row turned off, the bindings laid out again); blocked: 0, or
   why no press is Sprint's or the game's now: SPRINT_BLOCKED (Insert open, the flute waiting for a note, a test run that
   keeps the player out), which ends a held sprint and not a toggled one, and SPRINT_AWAY (toggled, the player's input
   does not reach the game: Insert open, the focus lost), which also holds a toggled sprint as it is. Returns the buttons,
   with LS while a press of the left stick that began outside gameplay is held. And SPRINT_PAUSE: Plus or Minus pressed at
   this read (the game's pause or its panel opens), which holds a toggled sprint while the game stops under them. */
uint64_t hos_sprint_input(uint64_t buttons, int on, int down, int l3, int toggle, int reset, int blocked) {
    static int was_down, passing;
    const int away = (blocked & SPRINT_AWAY) != 0;
    if ((blocked & SPRINT_PAUSE) && toggle) STORE(pause_pressed, 1);
    blocked = (blocked & (SPRINT_BLOCKED | SPRINT_AWAY)) != 0;
    down = down != 0;
    if (!on || toggle != LOAD(toggled)) STORE(active, 0), STORE(pressed, 0);
    STORE(enabled, on), STORE(toggled, toggle);
    if (!on) {
        STORE(latched, 0), STORE(held, 0), STORE(holding, 0);
        STORE(polls, GAMEPLAY_POLLS);
        was_down = down, passing = 0;
        return buttons;
    }
    const int n = LOAD(polls);
    if (n <= GAMEPLAY_POLLS) STORE(polls, n + 1);
    const int event = event_running();
    const int gameplay = n < GAMEPLAY_POLLS && !event;
    /* A press is decided at its start, for its whole length: Sprint's when it begins in gameplay; else the game's (the
       left stick's press as LS), and no sprint's. */
    if (down && !was_down) {
        const int mine = gameplay && !blocked;
        STORE(latched, mine);
        if (mine) STORE(pressed, 1);
        passing = !mine && !blocked && l3;
    } else if (!down) {
        STORE(latched, 0);
        passing = 0;
    }
    /* A toggled sprint is the hero's state's to end, not the input's: blocked ends none (the flute's note wait is the hero's
       PlayMusic, which does; a test run's input keeps the player's Sprint out, not its own sprint), and Insert open and the
       focus lost hold it as it is, as the game's pause does (hos_sprint_step). An event (a conversation, a cutscene) is
       the hero's state: it ends it. */
    const int hold = toggle && away && !event;
    if (blocked || event) {
        STORE(latched, 0);
        if (event && toggle && LOAD(active)) said(0, "an event (a conversation, a cutscene)");
        if (event || !toggle) STORE(active, 0), STORE(pressed, 0);
        if (blocked) passing = 0;
    }
    STORE(holding, hold);
    was_down = down;
    if (reset) STORE(reset_pending, 1), STORE(pressed, 0);
    STORE(held, down);
    STORE(zl_held, (buttons & BIT_ZL) != 0);
    return passing ? buttons | BIT_LS : buttons;
}

/* The sprint for this update of the hero, from his state and Sprint's presses: 1 when it is on. resumed: the hero was not updated
   for a while before this update (a load). menu: the game's pause or panel screen updated. */
int hos_sprint_step(int kind, int resumed, int menu) {
    int on = LOAD(active);
    const int was = on;
    const char *why = NULL;
    if (__atomic_exchange_n(&reset_pending, 0, __ATOMIC_RELAXED)) on = 0, why = "the row turned off or the controls laid out";
    if (LOAD(toggled) && LOAD(holding)) {
        /* Insert open or the focus lost: the sprint as it is, a press kept for later; back, the time a press gives to start
           moving again, as after a pause or a load, so a player who stopped in the menu is not stopped by it */
        if (on) moved = 0, wait_frames = 0;
        if (was && !on && why) said(0, why);
        STORE(active, on);
        return on;
    }
    /* Screen updates, not the hero's position, tell us when the menu is open and when it closes. */
    if (__atomic_exchange_n(&pause_pressed, 0, __ATOMIC_RELAXED) && !paused && LOAD(toggled) && on)
        pause_wait = PAUSE_OPEN_FRAMES;
    if (menu && LOAD(toggled)) {
        paused = 1, pause_wait = 0, moved = 0, wait_frames = 0;
        STORE(pressed, 0);
        STORE(active, on);
        return on;
    }
    if (paused) paused = 0, resumed = 1;
    if (pause_wait > 0) {
        pause_wait -= frame_step_frames();
        if (kind == WAIT) kind = KEEP;
    }
    const int press = __atomic_exchange_n(&pressed, 0, __ATOMIC_RELAXED);
    const int zl = LOAD(zl_held);
    if (zl) kind = STOP;
    if (!LOAD(enabled)) on = 0;
    else if (!LOAD(toggled)) on = LOAD(held) && LOAD(latched) && kind != STOP;
    else if (press) {
        if (on) on = 0, why = "the next press";
        else if (kind != STOP) on = 1, moved = kind == MOVE, wait_frames = 0, why = "a press";
    } else if (on) {
        if (resumed) moved = 0, wait_frames = 0;
        if (kind == STOP) on = 0, why = zl ? "ZL held" : "The hero's state, another action";
        else if (kind == WAIT) {
            wait_frames += frame_step_frames();
            if (wait_frames > (moved ? WAIT_STOP_FRAMES : WAIT_START_FRAMES))
                on = 0, why = moved ? "The hero stopped" : "The hero did not start moving after the press";
        } else {
            wait_frames = 0;
            moved |= kind == MOVE;
        }
    }
    if (LOAD(toggled) && on != was && why) said(on, why);
    STORE(active, on);
    return on;
}

/* (recomp/game_patches.py) f_804caa80 at 0x804ce798, after its load of the hero's input flags into x10 (the hero in x19): the flags
   for the sprint's start and keep tests. */
void hos_sprint_hero(Ctx *c) {
    int hos_game_menu_sprint_active(void);
    if (!LOAD(enabled)) return;
    if (!is_hero(c->x[19])) return;
    const int resumed = LOAD(polls) >= GAMEPLAY_POLLS;   /* (no update of the hero for that many reads: a pause, a load) */
    STORE(polls, 0);
    const int kind = state_kind(c->x[19], resumed);
    if (hos_sprint_step(kind, resumed, hos_game_menu_sprint_active())) c->x[10] |= DASH_INPUT;
}

/* (recomp/game_patches.py) f_80c225d0 at 0x80c27f3c, after its load of the same flags' low byte into x8 (the hero in x19): the
   stance and camera update. */
void hos_sprint_stance(Ctx *c) {
    if (LOAD(enabled) && LOAD(active) && is_hero(c->x[19])) c->x[8] |= DASH_INPUT;
}
