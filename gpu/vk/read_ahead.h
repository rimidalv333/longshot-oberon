// (2026-12-22, TURBO8 / HT1) RX_VK_READER (on with RX_VK_TURBO=1; =0 off): a thread that reads the stream ahead of the replay and fetches what the
// replay will look at, into the cache the two share (_tools/tests/read_ahead_test.cpp). No Vulkan here.
//
// The render thread is the longest thing in a frame of 3,000 draws and more, and over half of its time is waits on memory (turbo7.log's
// samples): what the game's threads wrote on the other four cores (the stream, the uniform blocks its handles are in), and the renderer's
// own records of ~1,000 programs and ~2,000 textures, 25-30 first looks a draw, one after another. The console's memory takes
// ~140 ns to answer. A line another core of the same half of the processor has is there in a fifth of that. That half is the
// replay's, the recorder's and two or three processors with next to nothing on them.
//
// So one of those walks the same ops some 100 draws ahead: it changes nothing, decides nothing and hands nothing over; it only looks, or
// fetches (a fetch of an address that is not there does nothing). What it reads itself is the stream and tables of the renderer's that are
// never freed. A submission's stream is let go of by the game once the GPU has drawn it: the reader says which submission it is reading
// (Shared::held) before it looks whether the replay is still at or behind it, and let_go() keeps the game's answer below that.
// Whether it helps, and from which processor, is measured on the machine: Tuner.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace read_ahead {

/// What the replay tells the reader: the streams it goes through, and where it stands
struct Shared {
    static constexpr int kStreams = 96;
    static constexpr uint64_t kAt = (1ull << 56) - 1;
    alignas(64) std::atomic<uint64_t> pos{0};        // (the stream's number in the list << 56 | the op it stands at)
    std::atomic<uint64_t> gen{0};                    // (which list: odd while it is being written)
    std::atomic<int> n{0};                           // (its streams; 0: none)
    alignas(64) std::atomic<const uint8_t*> from[kStreams]{};
    std::atomic<uint64_t> whose[kStreams]{};         // (the submission each belongs to: its fence value, 1 and up)
    alignas(64) std::atomic<uint64_t> held{0};       // (the reader's: the submission it is reading; 0: none)

    /// (any thread) The GPU is done with everything up to `done`: up to where the game may let its recordings go. A value read before the call
    uint64_t let_go(uint64_t done) const {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const uint64_t h = held.load(std::memory_order_seq_cst);
        return h && h <= done ? h - 1 : done;
    }
};

/// The replay's side: one thread
class Teller {
public:
    explicit Teller(Shared& s) : s_(s) {}
    /// The replay is about to go through what begins at `first`. True: the list told last has it, and the replay is said to stand there.
    /// False: the list is to be told anew (open, add for each submission, close)
    bool goes_on(const uint8_t* first) {
        for (int i = at_; i < n_; i++)
            if (list_[i] == first || (i == at_ && now_ == first)) {
                stand(i, first);
                return true;
            }
        return false;
    }
    void open() {
        const uint64_t g = s_.gen.load(std::memory_order_relaxed);
        s_.gen.store(g + 1, std::memory_order_seq_cst);
        n_ = 0, at_ = 0, in_ = false;
    }
    /// (start: where in the first of them, null: its beginning)
    void add(const uint64_t* handles, int n, const uint8_t* start, uint64_t whose) {
        for (int i = 0; i < n && n_ < Shared::kStreams; i++) {
            if (!handles[i]) continue;
            const uint8_t* const p = start ? start : reinterpret_cast<const uint8_t*>(handles[i]);
            start = nullptr;
            list_[n_] = p, whose_[n_] = whose;
            s_.from[n_].store(p, std::memory_order_relaxed), s_.whose[n_].store(whose, std::memory_order_relaxed);
            n_++;
        }
    }
    void close() {
        s_.n.store(n_, std::memory_order_relaxed);
        if (n_) stand(0, list_[0]);
        s_.gen.fetch_add(1, std::memory_order_seq_cst);
        told_ += n_ != 0;
    }
    /// The replay enters a stream (one the list does not have is not told of)
    void enter(const uint8_t* p) {
        if (goes_on(p)) return;
        in_ = false, lost_ += n_ != 0;
    }
    /// It stands at this op of it now
    void at(const uint8_t* p) {
        if (in_) now_ = p, s_.pos.store(top_ | (uint64_t)(uintptr_t)p, std::memory_order_release);
    }
    /// The submission is replayed, about to go to the GPU, and its memory to be used again after: on to the next one's streams, if the list has them
    void leave(uint64_t whose) {
        if (!n_) return;
        int i = at_;
        while (i < n_ && whose_[i] == whose) i++;
        if (i == at_ || i == n_) return done();
        stand(i, list_[i]);
    }
    void done() {
        if (!n_) return;
        n_ = 0, at_ = 0, in_ = false;
        s_.n.store(0, std::memory_order_relaxed);
        s_.gen.fetch_add(2, std::memory_order_seq_cst);
    }
    bool telling() const { return n_ != 0; }
    int64_t told_ = 0, lost_ = 0;

private:
    void stand(int i, const uint8_t* p) {
        at_ = i, now_ = p, in_ = true, top_ = (uint64_t)i << 56;
        s_.pos.store(top_ | (uint64_t)(uintptr_t)p, std::memory_order_seq_cst);
    }

    Shared& s_;
    const uint8_t* list_[Shared::kStreams]{};
    uint64_t whose_[Shared::kStreams]{};
    const uint8_t* now_ = nullptr;
    int n_ = 0, at_ = 0;
    bool in_ = false;            // (the replay is in a stream of the list)
    uint64_t top_ = 0;
};

enum class Did { Nothing, Ahead, Read };

/// The reader's side. Ops (the caller's reading of the stream):
///   bool step(const uint8_t*& p)   looks at the op at p and moves p past it; false: the stream ends there
///   void begin()                   another list, or a jump: nothing is known of the state
template <class Ops>
class Reader {
public:
    static constexpr int kLook = 8;      // (ops between two looks at where the replay is)
    explicit Reader(Shared& s) : s_(s) {}
    /// Reads on, `looks` times kLook ops at most, until it is `most` bytes ahead of the replay or the list ends
    Did go(Ops& ops, size_t most, int looks) {
        const uint64_t g = s_.gen.load(std::memory_order_acquire);
        if (g & 1) return Did::Nothing;
        if (g != gen_) {
            const int n = std::clamp(s_.n.load(std::memory_order_relaxed), 0, Shared::kStreams);
            for (int i = 0; i < n; i++) from_[i] = s_.from[i].load(std::memory_order_relaxed), whose_[i] = s_.whose[i].load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (s_.gen.load(std::memory_order_relaxed) != g) return Did::Nothing;
            gen_ = g, n_ = n, i_ = 0, cum_[0] = 0;
            if (n) p_ = from_[0], ops.begin();
        }
        if (i_ >= n_) return Did::Nothing;
        struct Held {
            Shared& s;
            ~Held() { s.held.store(0, std::memory_order_release); }
        } let_go{s_};
        for (int k = 0; k < looks; k++) {
            // (first the word that keeps the stream's memory, then the look whether the replay has left it: nothing of it is read else)
            s_.held.store(whose_[i_], std::memory_order_seq_cst);
            const uint64_t pos = s_.pos.load(std::memory_order_seq_cst);
            if (s_.gen.load(std::memory_order_seq_cst) != gen_) return Did::Read;
            const int ri = (int)(pos >> 56);
            const uint8_t* const at = reinterpret_cast<const uint8_t*>(pos & Shared::kAt);
            if (ri >= n_) return Did::Nothing;
            if (ri > i_) {   // (passed: on from where the replay stands, once that one is held)
                i_ = ri, p_ = at, from_[ri] = at, cum_[ri] = 0, passed_++, ops.begin();
                continue;
            }
            if (ri == i_ && at > p_) p_ = at, passed_++, ops.begin();
            const int64_t ahead = (cum_[i_] + (p_ - from_[i_])) - (cum_[ri] + (at - from_[ri]));
            if (ahead >= (int64_t)most) return Did::Ahead;
            sum_ahead_ += ahead, looks_++;
            for (int o = 0; o < kLook; o++) {
                if (ops.step(p_)) continue;
                cum_[i_ + 1] = cum_[i_] + (p_ - from_[i_]);
                if (++i_ >= n_) return Did::Nothing;
                p_ = from_[i_];
                break;
            }
        }
        return Did::Read;
    }
    int64_t passed_ = 0, looks_ = 0, sum_ahead_ = 0;   // (times the replay had passed it; its looks, and how far ahead it was at each)

private:
    Shared& s_;
    uint64_t gen_ = 0;
    int n_ = 0, i_ = 0;
    const uint8_t* p_ = nullptr;
    const uint8_t* from_[Shared::kStreams + 1]{};
    uint64_t whose_[Shared::kStreams + 1]{};
    int64_t cum_[Shared::kStreams + 1]{};
};

/// Which of a few ways of doing something is the quickest here: tried in turn, a few frames each, round after round, in frames that are alike
/// enough. A turn's worth is its frames' middle one, by the time for a piece of work: one or a few in which something else happened (new
/// textures: a town makes some in every other frame) do not count. A round counts when all its turns' frames were heavy and drew about the same
class Tuner {
public:
    static constexpr int kMost = 6;
    static constexpr int kSettle = 3, kFrames = 14;   // (a turn: that many frames not counted, then that many that are)
    /// ways: how many (the first is what is kept unless another is better by `margin`), rounds: how many that count before it is settled
    Tuner(int ways, int rounds, double margin) : ways_(std::clamp(ways, 1, kMost)), rounds_(rounds), margin_(margin) {}

    int way() const { return settled_ ? best_ : order(turn_); }
    bool settled() const { return settled_; }
    int rounds() const { return n_; }
    double score(int w) const { return n_ ? sum_[w] / n_ : 0; }   // (what a piece of work took this way, against the mean of the ways: -0.05: 5 % less)
    double mean() const { return n_ ? sum_mean_ / n_ : 0; }

    /// A frame is over: how long the work took, how much of it there was, and whether it was one to go by. True when that settled it
    bool frame(double ns, double work, bool good) {
        if (settled_) return false;
        if (!good || work <= 0) {   // (a frame or two that tell nothing are passed over; more of them, and the round is started over: another place)
            if (++skipped_ > kPass) bad_ += started_, restart();
            return false;
        }
        started_ = true;
        if (++f_ > kSettle) each_[f_ - kSettle - 1] = ns / work, w_[turn_] += work;
        if (f_ < kSettle + kFrames) return false;
        std::sort(each_, each_ + kFrames);
        t_[turn_] = (each_[kFrames / 2 - 1] + each_[kFrames / 2]) / 2, f_ = 0;
        if (++turn_ < ways_) return false;
        double lo = 1e300, hi = 0, mean = 0;
        for (int i = 0; i < ways_; i++) lo = std::min(lo, w_[i]), hi = std::max(hi, w_[i]), mean += t_[i] / ways_;
        if (hi > lo * 1.2) {
            bad_++, restart();
            return false;
        }
        for (int i = 0; i < ways_; i++) sum_[order(i)] += t_[i] / mean - 1.0;
        sum_mean_ += mean, n_++, shift_++;
        restart();
        if (n_ < rounds_) return false;
        best_ = 0;
        for (int w = 1; w < ways_; w++)
            if (sum_[w] < sum_[best_] && (best_ || (sum_[w] - sum_[0]) / n_ < -margin_)) best_ = w;
        return settled_ = true;
    }
    int64_t bad_ = 0;

private:
    static constexpr int kPass = 6;                                 // (frames passed over in a round)
    int order(int turn) const { return (turn + shift_) % ways_; }   // (each round begins with another one)
    void restart() {
        turn_ = 0, f_ = 0, skipped_ = 0, started_ = false;
        for (int i = 0; i < kMost; i++) t_[i] = w_[i] = 0;
    }
    int ways_, rounds_;
    double margin_;
    int turn_ = 0, f_ = 0, shift_ = 0, n_ = 0, best_ = 0, skipped_ = 0;
    bool settled_ = false, started_ = false;
    double t_[kMost]{}, w_[kMost]{}, each_[kFrames]{}, sum_[kMost]{}, sum_mean_ = 0;
};

}   // namespace read_ahead
