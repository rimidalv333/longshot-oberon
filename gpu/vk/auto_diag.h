// (2026-12-22, TURBO5 / DIAG1) RX_VK_DIAG=1: one run that answers several questions. Off unless set; the rules alone here, no Vulkan
// (_tools/tests/auto_diag_test.cpp), the numbers and the switches in vk_replay.cpp (diag_present).
//
// Stand still where a scene is heavy. After ~4 s of a steady picture (1,000 draws a frame or more) the plan runs by itself, about
// a minute at 50 fps:
//   1. three windows of 100 frames as the game is set up: fps, the render thread's work, the GPU's; the CPU sampler over them
//      (host/ps5/win32_ps5.c, /app0/ps5_samples.txt),
//   2. each of the new levers switched off and on again, twice, a window each, in the same picture: what each is worth there,
//   3. one window with the GPU's work timed by pass, dispatch and barrier (vk_gprof.cpp),
// and a few lines in the log. The next heavy place starts another, eight a run at most. A picture that changes (the player
// moved on) ends it with what it has. Dynamic resolution stands still meanwhile. RX_VK_DIAG=2 (TURBO6): 1 and 3 alone, ~15 s a place.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace mkwvk::auto_diag {

enum Lever : uint32_t {
    kBarriers = 1,   // GB1: barriers that keep the GPU's L2 cache
    kLive = 2,       // CO2: the replay reads the game's memory as it is
    kRing = 4,       // RW1: the recorder's ring kept short
    kPrefetch = 8,   // PF1: what a draw will read, fetched at its bind
    kPush = 16,      // PW1: a draw's descriptors pushed in one packed piece
    kActors = 32,    // AN1: the scene's actors noted on a thread of their own
    kPack = 64,      // FBATCH4: the mesh fallback's headers made on the GPU, its indirect draws in batches
    kLean = 128,     // BD1 (TURBO8): a draw's descriptors without what is only there for tests
};
/// The levers held off just now: a comparison's other half. (A line nobody writes but between two windows)
inline std::atomic<uint32_t> g_off{0};
inline bool held(uint32_t lever) { return (g_off.load(std::memory_order_relaxed) & lever) != 0; }

struct Totals {   // (since the start)
    int64_t draws = 0, replay_ns = 0, gpu_ns = 0, wall_ns = 0;
};
struct Mean {
    double frames = 0, draws = 0, replay = 0, gpu = 0, wall = 0;   // (sums; ms)
    void add(const Totals& a, const Totals& b, int n) {
        frames += n, draws += (double)(b.draws - a.draws), replay += (b.replay_ns - a.replay_ns) / 1e6;
        gpu += (b.gpu_ns - a.gpu_ns) / 1e6, wall += (b.wall_ns - a.wall_ns) / 1e6;
    }
    double of(double v) const { return frames ? v / frames : 0; }
};

class Plan {
public:
    static constexpr int kWindow = 100, kSettle = 20, kBase = 3, kRounds = 2, kMost = 8;
    static constexpr double kHeavy = 1000, kSteady = 0.05, kMoved = 0.12, kElsewhere = 0.15;

    struct Now {
        uint32_t off = 0;        // the levers held off for the next frames
        bool spans = false;      // the GPU's work timed
        bool began = false;      // (this frame: a place's plan starts, its number in scene())
        bool spans_done = false;
        bool ended = false;
    };
    void lever(uint32_t bit, std::string what) { levers_.push_back({bit, std::move(what), {}, {}}); }
    bool busy() const { return at_ >= 0; }
    int scene() const { return scene_; }
    std::vector<std::string> take_lines() { return std::exchange(lines_, {}); }

    /// (once a present) t: the totals as of now
    Now step(const Totals& t) {
        Now now;
        if (!frame_) from_ = t;
        frame_++;
        if (at_ < 0) {   // (watching for a place)
            if (frame_ < kWindow) return now;
            const double d = (double)(t.draws - from_.draws) / kWindow;
            frame_ = 0;
            if (!away_ && std::abs(d - base_draws_) > kElsewhere * base_draws_) away_ = true;
            const bool steady = d >= kHeavy && last_draws_ > 0 && std::abs(d - last_draws_) <= kSteady * last_draws_;
            last_draws_ = d;
            still_ = steady ? still_ + 1 : 0;
            if (still_ < 2 || !away_ || scene_ >= kMost) return now;
            scene_++, at_ = 0, thrown_ = 0, base_ = {}, began_ns_ = t.wall_ns, base_draws_ = d, away_ = false, still_ = 0;
            for (L& l : levers_) l.on = l.no = {};
            now.began = true;
            return now;
        }
        now = set();
        if (frame_ == kSettle) mark_ = t;
        if (frame_ < kWindow) return now;
        const int n = kWindow - kSettle;
        const double d = (double)(t.draws - mark_.draws) / n;
        frame_ = 0;
        if (std::abs(d - base_draws_) > kMoved * base_draws_) {   // (another picture: this window says nothing of the one before)
            if (++thrown_ < 3) return now;                         // (once more)
            return finish(t, true);
        }
        thrown_ = 0;
        const int steps = kBase + (int)levers_.size() * 2 * kRounds;
        if (at_ < kBase) base_.add(mark_, t, n);
        else if (at_ < steps) {
            L& l = levers_[(size_t)(at_ - kBase) / (2 * kRounds)];
            ((at_ - kBase) % 2 ? l.on : l.no).add(mark_, t, n);
        }
        at_++;
        if (at_ > steps) {
            Now last = finish(t, false);
            last.spans_done = true;
            return last;
        }
        return set();
    }

private:
    struct L {
        uint32_t bit;
        std::string what;
        Mean on, no;
    };
    Now set() const {
        Now now;
        const int k = at_ - kBase, steps = (int)levers_.size() * 2 * kRounds;
        if (k >= 0 && k < steps && k % 2 == 0) now.off = levers_[(size_t)k / (2 * kRounds)].bit;
        now.spans = k == steps;
        return now;
    }
    Now finish(const Totals& t, bool moved) {
        char b[420];
        const Mean& m = base_;
        if (m.frames) {
            const double f = m.of(m.wall), r = m.of(m.replay), d = m.of(m.draws);
            snprintf(b, sizeof b, "vk: diag %d: %.0f draws a frame: %.1f fps (%.2f ms a frame); the render thread works %.2f ms of it "
                     "(%.2f us a draw), the GPU %.2f ms%s", scene_, d, f ? 1000 / f : 0, f, r, d ? 1000 * r / d : 0, m.of(m.gpu),
                     moved ? " (the picture changed before the end)" : "");
            lines_.push_back(b);
        }
        for (const L& l : levers_) {
            if (!l.on.frames || !l.no.frames) continue;
            const double rn = l.on.of(l.on.replay), ro = l.no.of(l.no.replay), gn = l.on.of(l.on.gpu), go = l.no.of(l.no.gpu);
            const double fn = l.on.of(l.on.wall), fo = l.no.of(l.no.wall);
            snprintf(b, sizeof b, "vk: diag %d:   %s: with it %+.2f ms render thread, %+.2f GPU, %+.2f a frame (%.2f / %.2f / %.2f; "
                     "without %.2f / %.2f / %.2f)", scene_, l.what.c_str(), rn - ro, gn - go, fn - fo, rn, gn, fn, ro, go, fo);
            lines_.push_back(b);
        }
        at_ = -1, frame_ = 0, last_draws_ = 0, still_ = 0, away_ = moved;
        Now now;
        now.ended = true;
        (void)t;
        return now;
    }

    std::vector<L> levers_;
    std::vector<std::string> lines_;
    Totals from_, mark_;
    Mean base_;
    int frame_ = 0, at_ = -1, scene_ = 0, still_ = 0, thrown_ = 0;
    double last_draws_ = 0, base_draws_ = 0;
    int64_t began_ns_ = 0;
    bool away_ = true;
};

} // namespace mkwvk::auto_diag
