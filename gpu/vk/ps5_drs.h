// (2026-12-21, TURBO1 Phase 3) PS5 Native-Mode Dynamic Resolution Scaling controller.
// Pure deterministic controller: no Vulkan, no menu writes, zero .bss bloat.
// Uses PS5's live 5%-step render scale (35..100%) without ever mutating opts.res_scale on disk.
// - Ceiling: opts.res_scale (never scales above the player's chosen render scale).
// - Floor: RX_VK_DRS_MIN (default 75%, configurable 50..95% in 5% steps).
// - CPU-bound guard: never steps down when GPU time < 78% of frame budget.
// - Fast step-down: 3 consecutive windows > 92% GPU budget (2 windows > 115% severe overload).
// - Conservative step-up: post-drop cooldown + 8 consecutive windows < 72% budget & projected < 86%,
//   with exponential bounce backoff so borderline scenes settle with zero seesaw.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace mkwvk::ps5_drs {

constexpr float kMinDraws = 150.0f;
constexpr float kCpuBoundGpuShare = 0.78f;
constexpr float kStepDownGpuShare = 0.92f;
constexpr float kSevereGpuShare = 1.15f;
constexpr float kStepUpGpuShare = 0.72f;
constexpr float kProjectedUpCap = 0.86f;
constexpr float kBounceStep = 0.05f;
// (TURBO5, DRS1) with the game and the renderer a frame apart (RX_VK_OVERLAP2=4) the frame takes the longer of the CPU's and the
// GPU's time: a smaller picture helps only while the GPU is at work nearly all of it. A frame the replay holds up, or one kept to 30
// by the menu's cap, keeps its size
constexpr float kGpuBusy = 0.88f;
constexpr int kStepDownWindows = 3;
constexpr int kSevereWindows = 2;
constexpr int kStepUpWindows = 8;
constexpr int kBaseCooldown = 10;
constexpr int kMaxCooldown = 40;
constexpr int kBounceDecay = 80;
constexpr int kStepPct = 5;

inline float project_gpu_ms(float gpu_ms, int cur_pct, int next_pct) {
    if (cur_pct <= 0) return gpu_ms;
    const float r = (float)next_pct / (float)cur_pct;
    // 35% fixed geometry/compute + 65% pixel-fill scaled quadratically with linear resolution scale.
    return gpu_ms * (0.35f + 0.65f * r * r);
}

enum class Action : int { Inactive = 0, Hold = 1, StepDown = 2, StepUp = 3 };

struct Sample {
    float gpu_ms = 0.0f;
    float draws = 0.0f;
    float native_fps = 0.0f;
    int target_fps = 58;
    int ceiling_pct = 90;
    int floor_pct = 75;
    bool active = false;
    bool apart = false;   // (the CPU and the GPU work on frames of their own: kGpuBusy)
};

struct Result {
    Action action = Action::Inactive;
    int old_pct = 0;
    int new_pct = 0;
    float budget_ms = 0.0f;
};

struct Controller {
    int cur_pct = 0;
    int last_ceiling = 0;
    int over_win = 0;
    int severe_win = 0;
    int under_win = 0;
    int cooldown = 0;
    int since_up = -1;
    int bounce_level = 0;
    int bounce_pct = 0;
    int calm_win = 0;
    float min_over_gpu_ms = 0.0f;

    void reset() {
        cur_pct = 0;
        last_ceiling = 0;
        reset_hysteresis();
    }

    void reset_hysteresis() {
        over_win = 0;
        severe_win = 0;
        under_win = 0;
        cooldown = 0;
        since_up = -1;
        bounce_level = 0;
        bounce_pct = 0;
        calm_win = 0;
        min_over_gpu_ms = 0.0f;
    }

    static int snap5(int pct) { return std::clamp(((pct + 2) / 5) * 5, 35, 100); }

    Result update(const Sample& s) {
        Result out{};
        const int ceil_p = snap5(s.ceiling_pct);
        const int floor_p = std::min(ceil_p, snap5(s.floor_pct));
        if (!s.active || ceil_p <= floor_p) {
            reset();
            out.action = Action::Inactive;
            return out;
        }
        if (cur_pct == 0 || last_ceiling != ceil_p) {
            cur_pct = ceil_p;
            last_ceiling = ceil_p;
            reset_hysteresis();
        }
        cur_pct = std::clamp(cur_pct, floor_p, ceil_p);
        out.old_pct = out.new_pct = cur_pct;
        const int tfps = std::clamp(s.target_fps, 30, 120);
        const float budget = 1000.0f / (float)tfps;
        out.budget_ms = budget;
        out.action = Action::Hold;

        // Ignore menus / loading / empty frames so they don't pollute gameplay state.
        if (s.draws < kMinDraws || s.gpu_ms <= 0.01f) {
            over_win = 0;
            severe_win = 0;
            return out;
        }

        if (since_up >= 0) since_up++;
        const float share = s.gpu_ms / budget;

        // CPU-bound guard: if GPU has >= 22% idle margin, never step down (let recovery accumulate).
        const bool bound = !s.apart || s.gpu_ms * s.native_fps >= 1000.0f * kGpuBusy;
        const bool overloaded = share >= kStepDownGpuShare && s.native_fps < (float)tfps * 0.985f && bound;
        const bool severe = share >= kSevereGpuShare && s.native_fps < (float)tfps * 0.96f && bound;

        if (overloaded && share >= kCpuBoundGpuShare) {
            under_win = 0;
            calm_win = 0;
            over_win++;
            min_over_gpu_ms = (over_win == 1) ? s.gpu_ms : std::min(min_over_gpu_ms, s.gpu_ms);
            severe_win = severe ? (severe_win + 1) : 0;

            if (cur_pct > floor_p && (severe_win >= kSevereWindows || over_win >= kStepDownWindows)) {
                int next_p = std::max(floor_p, cur_pct - kStepPct);
                if (severe_win >= kSevereWindows) {
                    // Jump directly to the highest 5% stop projected to fit inside 95% budget.
                    for (int cand = next_p; cand >= floor_p; cand -= kStepPct) {
                        next_p = cand;
                        if (project_gpu_ms(min_over_gpu_ms, cur_pct, cand) <= budget * 0.95f) break;
                    }
                }
                // Bounce detection: stepping down shortly after stepping up backs off future step-ups.
                if (since_up >= 0 && since_up <= kBaseCooldown) {
                    bounce_level = std::min(bounce_level + 1, 3);
                    bounce_pct = next_p;
                }
                const int cd = std::min(kMaxCooldown, kBaseCooldown << bounce_level);
                cur_pct = next_p;
                over_win = 0;
                severe_win = 0;
                under_win = 0;
                cooldown = cd;
                since_up = -1;
                min_over_gpu_ms = 0.0f;
                out.action = Action::StepDown;
                out.new_pct = cur_pct;
                return out;
            }
            return out;
        }

        over_win = 0;
        severe_win = 0;
        min_over_gpu_ms = 0.0f;

        if (cooldown > 0) {
            cooldown--;
            return out;
        }
        if (bounce_level > 0 && ++calm_win >= kBounceDecay) {
            calm_win = 0;
            bounce_level--;
            if (bounce_level == 0) bounce_pct = 0;
        }

        if (cur_pct < ceil_p) {
            const int next_p = std::min(ceil_p, cur_pct + kStepPct);
            const float margin = (cur_pct == bounce_pct) ? (float)bounce_level * kBounceStep : 0.0f;
            const float up_share = std::max(0.45f, kStepUpGpuShare - margin);
            const float proj_cap = std::max(0.60f, kProjectedUpCap - margin);
            if (share <= up_share && project_gpu_ms(s.gpu_ms, cur_pct, next_p) <= budget * proj_cap) {
                if (++under_win >= kStepUpWindows) {
                    cur_pct = next_p;
                    under_win = 0;
                    since_up = 0;
                    out.action = Action::StepUp;
                    out.new_pct = cur_pct;
                    return out;
                }
            } else {
                under_win = 0;
            }
        } else {
            under_win = 0;
        }
        return out;
    }
};

// Runtime scale published to vk_menu.cpp resolution_scale() (0 = DRS inactive, else 35..100).
inline std::atomic<int> g_override_pct{0};
// Bumped whenever the player manually adjusts Render scale in the menu so DRS re-syncs its ceiling.
inline std::atomic<uint32_t> g_menu_edit_gen{0};

inline int active_scale_pct() { return g_override_pct.load(std::memory_order_relaxed); }
inline void set_active_scale_pct(int pct) { g_override_pct.store(pct, std::memory_order_relaxed); }
inline void note_menu_edit() {
    g_override_pct.store(0, std::memory_order_relaxed);
    g_menu_edit_gen.fetch_add(1, std::memory_order_relaxed);
}

}   // namespace mkwvk::ps5_drs
