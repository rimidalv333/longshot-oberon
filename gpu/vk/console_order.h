// (2026-12-22, TURBO5 / CO1) RX_VK_OVERLAP2=4, the frame loop in the console's order: the rules alone, no Vulkan
// (_tools/tests/console_order_test.cpp).
//
// The game's frame, read from its code (procFrame 0x8348c680, its end 0x8042cd20). While the game simulates and draws frame N, frame
// N-2 is finished on the GPU and N-1 is in flight there. At the end of N-1's work on the CPU its main thread
//   1. waits for N-2's fence (nvnSyncWait, lr 0x8042cde0),
//   2. runs RenderDisplay::calcGPU (0x80441630, six jobs): what may change only while the GPU is idle, ~20 pages a frame,
//   3. sets the event N-1's command buffers wait for (nvnEventSignal, lr 0x8348c78c), and goes on to N.
// Every read of GPU results in N is written for that: N-2's are there, N-1's may be or not, and what has to know carries its
// frame's number (the 0x3980 camera block at +0x1540, the 0x5b40 one at +0x58e4).
//
// Here the replay is the GPU's front end and it needs step 3 before it can start N-1. So the plain wait at step 1 left it idle
// until the GPU's last pass of N-2 was done (4 ms and more a frame), and a read in N of something N-1 writes too waited for
// N-1's replay: the frame took the replay and the game one after the other (turbo4.log: 20.2 + 7.8 ms), not the longer of the
// two. In the console's order:
//   1. returns once N-2 is recorded, when step 3 is still to come; the rest of that wait is owed,
//   3. pays it right after the signal: the replay goes on with N-1 meanwhile, and N starts with N-2 finished, as on the console;
//   a read of GPU results never waits for a submission newer than what the game has waited for (read_rule).
// What is left to guard is step 2, which now runs while the GPU finishes N-2: WindowPages.
//
// (TURBO6) Two waits for N-2 were left on the game's critical path: step 2's own reads of its results (each held for its writer, 2-3 ms
// before the GPU's last pass) and step 3's wait right after the signal (3 ms and more in the village, turbo5-a.log). Now
//   D1. step 2 takes each result a frame older instead (the visible counts of glows and flares: host/game_turbo6.c; the exposure's
//       sums: MT1), and the one block it resets for the GPU is reset on the GPU, in N-1's own commands (vk_replay.cpp co_reset_*);
//   D2. N starts at once, and the wait comes where it first writes what the GPU may still read: the per-draw blocks its actor and
//       culling jobs fill, past the first half of the frame (recomp/game_patches.py patch_turbo6 has the places). What it writes before
//       that is found as step 2's pages are, a frame further back: WindowPages::window_at.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace console_order {

/// What a read of GPU results waits for before the CPU goes on
enum class Read {
    Nothing,   // what wrote the range last is done
    Newer,     // the frame in flight writes it: the console's CPU reads what is there, and so does this one
    Writer,    // written by the frame the game was let on ahead of: that writer's part of it
    Owed,      // the same, with a newer writer over it: that whole frame
};
/// writer: the newest submission that wrote any of the range (its timeline value; 0: none), done: how far the GPU is, owed: the
/// fence the game was let on with before the GPU had reached it (0: none, all it has waited for is done)
inline Read read_rule(uint64_t writer, uint64_t done, uint64_t owed) {
    if (!writer || writer <= done) return Read::Nothing;
    if (!owed || owed <= done) return Read::Newer;
    return writer <= owed ? Read::Writer : Read::Owed;
}

/// The pages step 2 writes that the frame before had bound, learned as the game runs. The GPU may still read them for that
/// frame when the CPU changes them, so from then on a bind that touches one is made as a copy (vk_memory.cpp memory_co_bind).
/// Nearly all step 2 writes is N-1's own half of double-buffered blocks, which N-2 never bound, so this stays small or empty.
/// One thread (the replay's). A page is learned after it was written under a frame once: that one time it was not guarded
class WindowPages {
public:
    static constexpr unsigned kPageShift = 12;
    static constexpr uint64_t kPages = 1ull << 27;               // (the guest window: 512 GB)
    static constexpr unsigned kChunkShift = 18;                  // (1 GB of guest memory a chunk: 32 KB of bits)
    static constexpr size_t kChunks = (size_t)(kPages >> kChunkShift);
    static constexpr size_t kMostRanges = 1u << 15;              // (a frame's distinct ranges kept: the log is 256 KB at most)
    static constexpr size_t kMostLearned = 1u << 14;
    static constexpr uint64_t kForget = 3600;                    // (frames a learned page may go unwritten before it is let go)
    static constexpr uint64_t kWarm = 240, kEvery = 7;           // (every frame noted this long after a find; one in this many else:
                                                                 // an odd count, so both halves of double-buffered blocks are looked at)

    /// The frame recorded now is over (value: its present's); the next one's binds follow
    void frame_end(uint64_t value = 0) {
        frame_++;
        prev2_.swap(prev_), prev_.swap(cur_), cur_.clear();
        prev2_noted_ = prev_noted_, prev_noted_ = noting_;
        value3_ = value2_, value2_ = value1_, value1_ = value;
        noting_ = frame_ < warm_until_ || frame_ % kEvery == 0;
        if (noting_) std::fill(std::begin(filter_), std::end(filter_), ~0ull);
        if (frame_ % 512 == 0) forget();
    }
    bool noting() const { return noting_; }
    bool any() const { return any_; }
    size_t learned() const { return learned_.size(); }
    /// (TURBO6, CB1) How often the learned pages have changed, and each of them
    uint64_t changes() const { return changes_; }
    template <class F>
    void each_learned(F f) const {
        for (const auto& [p, at] : learned_) f(p);
    }
    uint64_t frame() const { return frame_; }

    /// (while noting()) a range bound where the game keeps it
    void note(uint64_t guest, uint64_t size) {
        if (!size || guest >> kPageShift >= kPages) return;
        const uint64_t a = guest >> kPageShift, b = std::min((guest + size - 1) >> kPageShift, kPages - 1);
        const uint64_t key = a << 32 | b;
        uint64_t& f = filter_[(a ^ a >> 7 ^ b << 3) & (kFilter - 1)];
        if (f == key) return;
        f = key;
        if (cur_.size() < kMostRanges) cur_.push_back(key);
    }
    /// Whether a learned page is in the range
    bool hit(uint64_t guest, uint64_t size) const {
        if (!any_ || !size) return false;
        uint64_t p = guest >> kPageShift;
        const uint64_t e = std::min((guest + size - 1) >> kPageShift, kPages - 1);
        while (p <= e) {
            const uint64_t* c = chunks_[p >> kChunkShift].get();
            if (!c) {
                p = ((p >> kChunkShift) + 1) << kChunkShift;
                continue;
            }
            const uint64_t in = p & ((1ull << kChunkShift) - 1), bit = in & 63, left = e - p;
            uint64_t w = c[in >> 6] >> bit;
            if (left < 63 - bit) w &= (2ull << left) - 1;
            if (w) return true;
            p += 64 - bit;
        }
        return false;
    }
    /// Step 2's pages (ascending or not) as the signal brings them: those the frame before bound are learned. How many are new
    size_t window(const uint32_t* pages, size_t n) {
        // (the frame before's binds: its present was recorded before this signal's job, so they are prev_)
        return find(prev_, prev_noted_, pages, n);
    }
    /// (TURBO6, D2) The same for the pages written between the signal and the game's wait for fence f: that frame's binds, which are
    /// one frame further back once the one after it is recorded. f: its present's value, or its last submission's before that
    size_t window_at(uint64_t f, const uint32_t* pages, size_t n) {
        const int at = place(f);
        return at == 1 ? find(prev_, prev_noted_, pages, n) : at == 2 ? find(prev2_, prev2_noted_, pages, n) : 0;
    }
    /// Which of the recorded frames fence f belongs to, when its binds were noted: 1 the last, 2 the one before it, 0 none
    int place(uint64_t f) const {
        if (f && f <= value1_ && f > value2_) return prev_noted_ ? 1 : 0;
        if (f && f <= value2_ && f > value3_) return prev2_noted_ ? 2 : 0;
        return 0;
    }
    void clear() {
        learned_.clear();
        changes_++;
        for (auto& c : chunks_) c.reset();
        any_ = false;
        warm_until_ = frame_ + kWarm;
    }

private:
    static constexpr size_t kFilter = 256;

    size_t find(const std::vector<uint64_t>& binds, bool noted, const uint32_t* pages, size_t n) {
        if (!n) return 0;
        if (any_)
            for (size_t i = 0; i < n; i++)
                if (auto it = learned_.find(pages[i]); it != learned_.end()) it->second = frame_;
        if (!noted || binds.empty()) return 0;
        sorted_.assign(pages, pages + n);
        std::sort(sorted_.begin(), sorted_.end());
        size_t added = 0;
        for (const uint64_t key : binds) {
            const uint32_t a = (uint32_t)(key >> 32), b = (uint32_t)key;
            if (b < sorted_.front() || a > sorted_.back()) continue;
            for (auto it = std::lower_bound(sorted_.begin(), sorted_.end(), a); it != sorted_.end() && *it <= b; ++it) added += learn(*it);
        }
        if (added) warm_until_ = frame_ + kWarm;
        return added;
    }
    bool learn(uint32_t page) {
        if (page >= kPages) return false;
        const auto [it, fresh] = learned_.try_emplace(page, frame_);
        if (!fresh) return false;
        changes_++;
        if (learned_.size() > kMostLearned) {   // (a pool being filled, not a frame's update: start over)
            clear();
            learned_.try_emplace(page, frame_);
        }
        auto& c = chunks_[page >> kChunkShift];
        if (!c) c = std::make_unique<uint64_t[]>((1ull << kChunkShift) / 64);
        const uint32_t in = page & ((1u << kChunkShift) - 1);
        c[in >> 6] |= 1ull << (in & 63);
        any_ = true;
        return true;
    }
    void forget() {
        for (auto it = learned_.begin(); it != learned_.end();) {
            if (frame_ - it->second < kForget) { ++it; continue; }
            const uint32_t in = it->first & ((1u << kChunkShift) - 1);
            if (auto& c = chunks_[it->first >> kChunkShift]) c[in >> 6] &= ~(1ull << (in & 63));
            it = learned_.erase(it);
            changes_++;
        }
        any_ = !learned_.empty();
    }

    std::unique_ptr<uint64_t[]> chunks_[kChunks];
    std::unordered_map<uint32_t, uint64_t> learned_;   // page -> the frame it was last written in step 2
    std::vector<uint64_t> cur_, prev_, prev2_;         // first page << 32 | last page: this frame's binds, the two before's
    uint64_t value1_ = 0, value2_ = 0, value3_ = 0;    // (the last three recorded frames' presents' values, the newest first)
    std::vector<uint32_t> sorted_;
    uint64_t filter_[kFilter]{};
    uint64_t frame_ = 0, warm_until_ = kWarm, changes_ = 0;
    bool noting_ = false, prev_noted_ = false, prev2_noted_ = false, any_ = false;
};

} // namespace console_order
