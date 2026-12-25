// (2026-12-23, TURBO10 / GS1) Where a frame's recordings are cut where the GPU is the one that sets the pace. The rules alone here, no Vulkan
// (_tools/tests/part_plan_test.cpp); vk_replay.cpp maybe_split asks, RX_VK_PART_PLAN=0: not asked, as before.
//
// A frame goes to the GPU in ~9 parts, each cut where the game ends a pass, or after 512 to 1,024 draws where it does not. In adult open field the GPU's
// frame is 16 ms, and it stood still for 1.3 to 2.9 ms more "for want of the next recording" (turbo9.log): it is through with the shadows quickly, then waits while
// a thousand of the scene's draws are recorded in one part, whose work, 7 ms of it, it could have been at all that time. So where the GPU sets the pace a part also
// ends once there is enough in it for the GPU to do and little left of what it was given.
//
// How long the GPU takes for a draw is known from the frames before, by the draw's place in the frame: each recording's own time, spread over what it held. Finer
// cuts make that finer
#pragma once

#include <algorithm>
#include <cstdint>

namespace part_plan {

class Plan {
public:
    static constexpr uint32_t kShift = 5, kPlaces = 512;   // (32 draws and dispatches a place, 16,384 in all; later ones count as the last place)
    static constexpr uint32_t kSlots = 64, kKept = 128;    // (recording slots; the recordings whose estimate is kept, by number)

    /// A draw or dispatch was recorded
    void work() {
        if (!n_) first_ = at_;
        part_ns_ += ns_[place(at_)];
        at_++, n_++;
    }
    /// The recording being made is over: it goes out as number seq, from slot
    void sent(uint32_t slot, uint64_t seq) {
        if (slot < kSlots) of_[slot] = {first_, n_};
        out_[seq % kKept] = {seq, part_ns_};
        last_ = seq, part_ns_ = 0, n_ = 0;
    }
    /// A present is recorded: the next frame's draws follow
    void frame_end() { at_ = 0; }
    /// The GPU's time for what slot last held (once; 0: not known)
    void took(uint32_t slot, int64_t ns) {
        if (slot >= kSlots) return;
        const Held h = of_[slot];
        of_[slot] = {};
        if (!h.n || ns <= 0) return;
        const float each = (float)ns / (float)h.n;
        for (uint32_t p = place(h.first), e = place(h.first + h.n - 1); p <= e; p++) {
            // (a place half in it counts half: the rest of it is the next recording's)
            const uint32_t a = std::max(h.first, p << kShift), b = p == kPlaces - 1 ? h.first + h.n : std::min(h.first + h.n, (p + 1) << kShift);
            const float share = std::min(1.0f, (float)(b - a) / (float)(1u << kShift));
            ns_[p] += (each - ns_[p]) * (ns_[p] > 0 ? 0.5f * share : 1.0f);
        }
    }
    /// What the part being recorded holds for the GPU so far, ns; and its draws
    float part_ns() const { return part_ns_; }
    uint32_t part_n() const { return n_; }
    /// What the GPU has left of the recordings it was given, ns; done: the last one it is through with. The one it is at counts half
    float ahead_ns(uint64_t done) const {
        float all = 0;
        const uint64_t from = last_ > kKept ? std::max(done, last_ - kKept) : done;
        for (uint64_t s = from + 1; s <= last_; s++) {
            const Out& o = out_[s % kKept];
            if (o.seq == s) all += s == from + 1 ? o.ns * 0.5f : o.ns;
        }
        return all;
    }

private:
    static uint32_t place(uint32_t at) { return std::min(at >> kShift, kPlaces - 1); }
    struct Held { uint32_t first = 0, n = 0; };
    struct Out { uint64_t seq = 0; float ns = 0; };
    float ns_[kPlaces]{};
    Held of_[kSlots]{};
    Out out_[kKept]{};
    uint64_t last_ = 0;
    uint32_t at_ = 0, first_ = 0, n_ = 0;
    float part_ns_ = 0;
};

/// Whether the GPU sets the pace, looked at every 30 presents: it works most of a 60th of a second, and the thread that records does not itself take all of
/// one. (A frame that thread holds up gets longer by each cut)
class Pace {
public:
    static constexpr int kEvery = 30;
    static constexpr double kGpuOn = 13.6e6, kGpuOff = 13.0e6, kReplayOn = 15.4e6, kReplayOff = 15.9e6;   // (ns a frame)
    bool gpu() const { return on_; }
    /// (a present: the GPU's and the recording thread's times so far, ns)
    void present(int64_t gpu_ns, int64_t replay_ns) {
        if (++n_ < kEvery) return;
        const double g = (double)(gpu_ns - gpu0_) / n_, r = (double)(replay_ns - replay0_) / n_;
        if (known_) on_ = on_ ? g >= kGpuOff && r <= kReplayOff : g >= kGpuOn && r <= kReplayOn;
        gpu0_ = gpu_ns, replay0_ = replay_ns, n_ = 0, known_ = true;
    }

private:
    int64_t gpu0_ = 0, replay0_ = 0;
    int n_ = 0;
    bool on_ = false, known_ = false;
};

/// The part ends here though the game's pass goes on: enough in it to be worth a cut (~0.05 ms), and the GPU nearly through with what it has. `least`: the draws
/// and dispatches a part has at least; done(): the last recording the GPU is through with, asked seldom
struct Cut {
    float worth_ns = 600e3f, low_ns = 1500e3f;
    uint32_t least = 24, asked = 0;
    template <class Done>
    bool now(const Plan& p, Done done) {
        if (p.part_ns() < worth_ns || p.part_n() < least || (++asked & 7)) return false;
        return p.ahead_ns(done()) < low_ns;
    }
};

}   // namespace part_plan
