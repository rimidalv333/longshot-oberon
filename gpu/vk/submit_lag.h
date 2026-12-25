// (2026-12-23, TURBO8 / SL1) Why the GPU stands still between two recordings: for want of the next one, or with that one handed over already. The rules
// alone here, no Vulkan (_tools/tests/submit_lag_test.cpp); vk_replay.cpp has the numbers (fo_collect) and the line, every 600 presents.
//
// A frame's recordings go out in ~9 submissions, and in heavy scenes the GPU stood still 3.4-4.0 ms a frame between them (turbo7.log). Its clock is not the
// CPU's: a start comes no sooner than the driver's call for it, so the smallest difference of the two seen lately is what one is ahead of the other by, and
// a start later than that is late by the rest
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace submit_lag {

/// When the driver's call for each of the last submissions began (the CPU's clock). One thread notes them, another asks a few frames later
class Calls {
public:
    static constexpr uint32_t kKept = 512, kJoined = 32;
    void made(uint64_t batch, int64_t ns) {
        At& a = at_[batch % kKept];
        a.batch.store(0, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        a.ns.store(ns, std::memory_order_relaxed);
        a.batch.store(batch, std::memory_order_release);
    }
    /// The batch's own call, or that of the later one it was joined to; 0: not known (any more)
    int64_t of(uint64_t batch) const {
        if (!batch) return 0;
        for (uint64_t b = batch; b < batch + kJoined; b++) {
            const At& a = at_[b % kKept];
            if (a.batch.load(std::memory_order_acquire) != b) continue;
            const int64_t ns = a.ns.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            return a.batch.load(std::memory_order_relaxed) == b ? ns : 0;
        }
        return 0;
    }

private:
    struct At {
        std::atomic<uint64_t> batch{0};
        std::atomic<int64_t> ns{0};
    };
    At at_[kKept];
};

/// The GPU's clock less the CPU's, from the starts of the last 96 to 192 recordings (a few tenths of a second: they drift apart by microseconds in that time)
class Clocks {
public:
    static constexpr int kBlock = 96;
    void add(int64_t gpu_ns, int64_t cpu_ns) {
        const int64_t d = gpu_ns - cpu_ns;
        now_ = n_ ? std::min(now_, d) : d;
        if (++n_ < kBlock) return;
        before_ = now_, known_ = true, n_ = 0;
    }
    bool known() const { return known_; }
    int64_t offset() const { return n_ ? std::min(before_, now_) : before_; }
    void clear() { n_ = 0, known_ = false; }

private:
    int64_t now_ = 0, before_ = 0;
    int n_ = 0;
    bool known_ = false;
};

struct Split {
    int64_t wanting = 0, late = 0;   // (ns: without work; with it handed over)
};
/// The GPU done at end and at work again at start, that work handed over at handed (all by one clock)
inline Split split(int64_t end, int64_t start, int64_t handed) {
    if (start <= end) return {};
    const int64_t h = std::clamp(handed, end, start);
    return {h - end, start - h};
}

}   // namespace submit_lag
