// (2026-12-21, TURBO1/2/3) Central opt-in switches for PS5 Native 50-60 FPS stack:
//   RX_VK_TURBO=1 enables proven wins unless an individual switch overrides it:
//     Phase 0: RX_VK_PROG_MEMO=1|check|0, RX_VK_FAST_PATHS=1|0, RX_VK_DISPATCH_WAIT=0|1, RX_VK_UMA_TUNE=0|1
//     Phase 1: RX_VK_PAR_RESOLVE=0|2|3|1|verify (opt-in: turbo2.log showed net +2.37 ms/f on PS5), RX_VK_PAR_RESOLVE_PIN=ff
//     Phase 2: RX_VK_OVERLAP2=4|1|2|verify|0 (4, the console's order: the default since TURBO5), RX_VK_OVERLAP2_SNAP_MB=64,
//              RX_VK_ASYNC_PRESENT=1|0
//     Phase 3: RX_VK_DRS=1|2|0, RX_VK_DRS_TARGET=60, RX_VK_DRS_MIN=75
//     TURBO5: RX_VK_CO_LIVE, RX_VK_METER_COPY, RX_VK_BARRIER_LEAN, RX_VK_FB_PACK, RX_VK_RECORDER_LAP_KB, RX_VK_PREFETCH, RX_VK_PUSH_PACKED,
//             RX_VK_ACTOR_THREAD (each where it is used; title/longshot_env.txt says what each one's 0 does)
// All off when RX_VK_TURBO is unset and individual switches are unset (zero regression to shipped 4.0.2).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace mkwvk::turbo {

inline bool env_is_off(const char* e) {
    if (!e || !*e) return true;
    return !std::strcmp(e, "0") || !std::strcmp(e, "off") || !std::strcmp(e, "OFF") ||
           !std::strcmp(e, "false") || !std::strcmp(e, "FALSE") || !std::strcmp(e, "no") || !std::strcmp(e, "NO");
}

inline bool on() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_TURBO");
        return e && *e && !env_is_off(e);
    }();
    return v;
}

/// Phase 0a: per-thread 512x4 ProgMemoTable + 1-slot ProgFastMru + 64 KiB FastSlotAns (0=off, 1=on, 2=check).
inline int prog_memo_mode() {
    static const int v = [] {
        const char* e = std::getenv("RX_VK_PROG_MEMO");
        if (!e || !*e) return on() ? 1 : 0;
        if (!std::strcmp(e, "check") || !std::strcmp(e, "2")) return 2;
        return env_is_off(e) ? 0 : 1;
    }();
    return v;
}

/// Phase 0b: #4274 CPU fast paths (state_dyn_gen, fast_vi_bind, batch_done_seen, occ_part_seqs,
/// BarrierFlagTls, payload_head/elems, UbUpdate::Bytes, recorder chunking, replayed_cache).
inline bool fast_paths_on() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_FAST_PATHS");
        if (!e || !*e) return on();
        return !env_is_off(e);
    }();
    return v;
}

/// Phase 0c: #4224 fewer barriers between game dispatches (true = legacy wait, false = elide between game dispatches).
inline bool dispatch_wait() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_DISPATCH_WAIT");
        if (!e || !*e) return !on();
        return !env_is_off(e);
    }();
    return v;
}

/// Phase 0d: #4025/#4274 UMA RADV part-limit & poll tuning (80/256/16 parts, 1500 us batch poll).
/// Opt-in only (TURBO3): turbo1/2 logs showed 80-draw splits increased parts +52% (15.8->24.1/f) and regressed cmd +0.47 ms/f.
inline bool uma_tune_on() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_UMA_TUNE");
        if (!e || !*e) return false;
        return !env_is_off(e);
    }();
    return v;
}

/// Phase 1: Same-CCX Parallel Pre-Resolve + Serial Recorder Emission.
/// Opt-in only (TURBO3): turbo2.log proved 2.80 ms/f wave overhead > 0.42 ms/f desc+pipe savings on PS5 Zen 2.
/// 0 = off, 1..4 = worker count (in addition to render_thread itself), -1 = verify (2 workers + full compare).
inline int par_resolve_mode() {
    static const int v = [] {
        const char* e = std::getenv("RX_VK_PAR_RESOLVE");
        if (!e || !*e) return 0;
        if (!std::strcmp(e, "verify") || !std::strcmp(e, "check")) return -1;
        if (env_is_off(e)) return 0;
        return std::clamp(std::atoi(e), 1, 4);
    }();
    return v;
}
inline int par_resolve_workers() {
    const int m = par_resolve_mode();
    return m < 0 ? 2 : m;
}
inline bool par_resolve_verify() { return par_resolve_mode() < 0; }

/// Phase 1 Zen 2 CCX affinity mask (hex, default 0xFF = CCX 0 sharing 4 MB L3 with render_thread & recorder).
inline uint64_t par_resolve_pin() {
    static const uint64_t v = [] {
        const char* e = std::getenv("RX_VK_PAR_RESOLVE_PIN");
        if (!e || !*e) return uint64_t{0xff};
        if (!std::strcmp(e, "0") || !std::strcmp(e, "off") || !std::strcmp(e, "none")) return uint64_t{0};
        return (uint64_t)std::strtoull(e, nullptr, 16);
    }();
    return v;
}

inline int par_resolve_min_draws() {
    static const int v = [] {
        const char* e = std::getenv("RX_VK_PAR_RESOLVE_MIN");
        return e && *e ? std::clamp(std::atoi(e), 8, 512) : 32;
    }();
    return v;
}

/// Phase 2: Snapshot + Early Game Release (Issue 997 safe).
/// 0 = off, 1 = aggressive (release on recorded + 1-frame GPU pacing + in-place snapshots),
/// 2 = conservative (release on last GPU-write/in-place part + snapshots), 3 = verify (snapshots + diff log, no early release),
/// 4 = the console's order (TURBO5, CO1: vk_replay.cpp's "console order"): the game let on once its frame is recorded and held
///     for the GPU right after it has signalled the next one, and no read of GPU results waits for a frame the console's
///     would not have finished; no snapshots but of the few pages found to need one. RX_VK_TURBO=1's own since TURBO5.
inline int overlap2_mode() {
    static const int v = [] {
        const char* e = std::getenv("RX_VK_OVERLAP2");
        if (!e || !*e) return on() ? 4 : 0;
        if (!std::strcmp(e, "verify") || !std::strcmp(e, "check") || !std::strcmp(e, "3")) return 3;
        if (!std::strcmp(e, "console")) return 4;
        if (env_is_off(e)) return 0;
        return std::clamp(std::atoi(e), 1, 4);
    }();
    return v;
}
/// (TURBO5, CO1) RX_VK_OVERLAP2=4, the console's order
inline bool console_order() { return overlap2_mode() == 4; }
/// (2026-12-22, TURBO6; each on with the console's order, =0: as TURBO5) D1, RX_VK_CO_NOWAIT: what the game does at a frame's end reads no
/// result of the frame still on the GPU; D2, RX_VK_CO_LATE: its wait for the GPU comes where the next frame first writes what the GPU
/// may still read, not right after the signal; R4, RX_VK_CO_DEPTH_OLD: the culling reads the depth block of the frame before last, always
inline bool co_switch(const char* name) {
    const char* e = std::getenv(name);
    return console_order() && (!e || !*e || !env_is_off(e));
}
inline bool co_nowait() {
    static const bool v = co_switch("RX_VK_CO_NOWAIT");
    return v;
}
inline bool co_late() {
    static const bool v = co_switch("RX_VK_CO_LATE");
    return v;
}
inline bool co_depth_old() {
    static const bool v = co_switch("RX_VK_CO_DEPTH_OLD");
    return v;
}
/// (2026-12-23, TURBO10 / MT2) RX_VK_CO_METER (=0: as before): the game reads the exposure's sums from their copies and sets those back to zero, not the block
/// the GPU adds them up in. Nothing it does there meets the GPU then, and it waits for nothing
inline bool co_meter_apart() {
    static const bool v = co_nowait() && co_switch("RX_VK_CO_METER");
    return v;
}
/// (2026-12-24, TURBO11.1 / MT4) RX_VK_METER_ALL (=0: the two known before): every program that adds the exposure's sums up is one (vk_draw.cpp meter_key)
inline bool meter_all() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_METER_ALL");
        return !(e && *e && env_is_off(e));
    }();
    return v;
}
/// (2026-12-22, TURBO7 / LA1: look_ahead.h) the next draws' programs fetched into the cache before the replay gets to them
inline bool look_ahead_on() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_LOOK_AHEAD");
        return e && *e ? !env_is_off(e) : on();
    }();
    return v;
}
/// (2026-12-22, TURBO7 / HE1: handle_eval.h) the textures' handle programs run without clearing what they do not read
inline bool handle_eval_on() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_HANDLE_EVAL");
        return e && *e ? !env_is_off(e) : on();
    }();
    return v;
}
/// (2026-12-22, TURBO7) UC1: draws with no depth target bind what the CPU may have written as copies. D3: the wait D2 moved ends with the
/// last work that reads the game's memory where it lies. D4: a frame of fewer draws and dispatches than this waits right after its signal
inline bool co_2d() {
    static const bool v = co_late() && co_switch("RX_VK_CO_2D");
    return v;
}
inline bool co_tail() {
    static const bool v = co_2d() && co_switch("RX_VK_CO_TAIL");
    return v;
}
/// (2026-12-23, TURBO10 / D5) RX_VK_CO_LAST (=0: as before): D3's last work is the scene's. The dispatches after its last draw (the upscaler's among them) read
/// copies as the interface does, and the block the frame's very last dispatch writes for the culling is waited for where that reads it. In every frame of
/// turbo7.log to turbo9.log that one write was D3's last work, so the game waited for the whole frame after all: 1.6 to 2.4 ms in up to two frames of three in
/// the open field
inline bool co_last() {
    static const bool v = co_tail() && co_depth_old() && co_switch("RX_VK_CO_LAST");
    return v;
}
inline int64_t co_light() {
    static const int64_t v = [] {
        const char* e = std::getenv("RX_VK_CO_LIGHT");
        return e && *e ? (int64_t)std::atoll(e) : (int64_t)1000;
    }();
    return v;
}
/// (TURBO1-4) the modes that copy what the GPU reads in place (the snapshot ring)
inline bool overlap2_snapshots() { return overlap2_mode() >= 1 && overlap2_mode() <= 3; }

inline uint64_t overlap2_snap_bytes() {
    static const uint64_t v = [] {
        const char* e = std::getenv("RX_VK_OVERLAP2_SNAP_MB");
        const int mb = e && *e ? std::clamp(std::atoi(e), 8, 256) : 64;
        return (uint64_t)mb << 20;
    }();
    return v;
}

/// Phase 2b (TURBO3): Hand native swapchain vkQueuePresentKHR to submits_main() immediately after the copy submit,
/// eliminating 2.6-3.4 ms/frame of submits_wait() blocking on render_thread (spec-synced before next acquire).
inline bool async_present_on() {
    static const bool v = [] {
        const char* e = std::getenv("RX_VK_ASYNC_PRESENT");
        if (!e || !*e) return on();
        return !env_is_off(e);
    }();
    return v;
}

/// Phase 3: Native-mode PS5 Dynamic Resolution Scaling (0=off, 1=on when FG off, 2=force on even with FG).
inline int drs_mode() {
    static const int v = [] {
        const char* e = std::getenv("RX_VK_DRS");
        if (!e || !*e) return on() ? 1 : 0;
        if (!std::strcmp(e, "force") || !std::strcmp(e, "2")) return 2;
        return env_is_off(e) ? 0 : 1;
    }();
    return v;
}

inline int drs_target_fps() {
    static const int v = [] {
        const char* e = std::getenv("RX_VK_DRS_TARGET");
        return e && *e ? std::clamp(std::atoi(e), 30, 120) : console_order() ? 60 : 58;   // (TURBO5: 60 with the console's order)
    }();
    return v;
}

inline int drs_min_pct() {
    static const int v = [] {
        const char* e = std::getenv("RX_VK_DRS_MIN");
        const int raw = e && *e ? std::clamp(std::atoi(e), 50, 95) : 75;
        return ((raw + 2) / 5) * 5;
    }();
    return v;
}

/// (2026-12-24, TURBO11 / DRS2) The floor for a picture of so many lines: 60 % of 1440 lines is 864, what 80 % of 1080 is. 75 % of 1440 is all of 1080, and a render
/// scale of 70 % chosen there lay under the floor, so nothing moved at all: turbo10-1440p-80scaling.log, 52 fps for 20 s with the GPU at 18 ms. A floor of
/// one's own (RX_VK_DRS_MIN) counts at any size
inline int drs_floor_pct(int lines) {
    static const bool own = [] { const char* e = std::getenv("RX_VK_DRS_MIN"); return e && *e; }();
    return own || lines <= 1200 ? drs_min_pct() : lines <= 1620 ? 60 : 50;
}

}   // namespace mkwvk::turbo
