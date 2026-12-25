// (2026-12-22, TURBO7 / LA1) RX_VK_LOOK_AHEAD (on with RX_VK_TURBO=1; =0 off): the next draws' programs fetched into the cache before the replay gets to
// them (_tools/tests/look_ahead_test.cpp). Hints alone: nothing is read, decided or changed by them.
//
// Where the render thread's time went in the village (turbo6.log's samples, 10,437 of them by instruction): half of it on 500 instructions, nearly
// all the first look at something another draw's work had pushed out of the cache: the program's record, its stages, their
// descriptor lists, its entries in the memos, its pipeline. 40-70 ns each on average, some 25 of them one after another at
// each change of program, 1 us of a draw's 3.5. The stream says which program comes next, and what a program's draw
// touches is the same from draw to draw: so the lines a draw touches are noted once (note), and fetched all together while the
// draw before it is still being made (step, second), or by a thread of its own well ahead of the replay (read_ahead.h, TURBO8).
//
// (2026-12-22, TURBO8 / LA2) The first table lost programs to each other and made each list again every 512 draws: ~160 lists a frame in
// the heavy places (turbo7.log), 0.2 ms of noting. Now two places for each program, a list made once and added to a few times later
// (a memo's entry that moved, the same program drawn another way), and room for twice the lines
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace look_ahead {

/// What a draw with a program touches, in the order it does: cache lines' addresses. Twelve lines of memory. Written by the replay's
/// thread; another may read it meanwhile, and fetch a line or two of what the list was
struct alignas(64) Recipe {
    static constexpr unsigned kMost = 94;
    std::atomic<const void*> prog{nullptr};    // (the stream's program object)
    std::atomic<uint32_t> n{0};
    uint32_t pad = 0;
    std::atomic<uintptr_t> line[kMost]{};
};
static_assert(sizeof(Recipe) == 768);

/// (Near: 3 the nearest cache, 2 the one after it)
template <int Near = 3> inline void fetch(const void* p) { __builtin_prefetch(p, 0, Near); }

/// Made and noted into by one thread (the replay's)
class Table {
public:
    static constexpr unsigned kBits = 11;            // (2,048 pairs: 3 MB, on the heap)
    static constexpr unsigned kWays = 2;
    static size_t slot(const void* prog) { return (size_t)(((uintptr_t)prog >> 3) * 0x9E3779B97F4A7C15ull >> (64 - kBits)); }

    /// A draw or dispatch with this program begins (serial: the program's own number, for an object used again for another). Whether what
    /// it touches is to be noted
    bool begin(const void* prog, uint64_t serial) {
        if (prog == last_ && (uint32_t)serial == last_serial_) [[likely]] {
            learning_ = nullptr;
            return false;
        }
        last_ = prog, last_serial_ = (uint32_t)serial;
        const size_t at = slot(prog);
        Tag* const t = &tags_[at * kWays];
        const uint32_t key = (uint32_t)serial * 2 + 1;   // (never 0)
        const uint16_t who = (uint16_t)((uintptr_t)prog >> 4);
        for (unsigned w = 0; w < kWays; w++) {
            if (t[w].key != key || t[w].who != who) continue;
            const uint16_t u = t[w].uses = (uint16_t)(t[w].uses + 1 ? t[w].uses + 1 : 1024);
            if (!again(u)) {
                learning_ = nullptr;
                return false;
            }
            learning_ = &all_[at * kWays + w], made_++;
            return true;
        }
        // (the place of the same object as another program had it, an empty one, else the one used less)
        const Recipe* const had = &all_[at * kWays];
        const bool same0 = had[0].prog.load(std::memory_order_relaxed) == prog, same1 = had[1].prog.load(std::memory_order_relaxed) == prog;
        const unsigned w = same0 ? 0 : same1 ? 1 : !t[0].key ? 0 : !t[1].key ? 1 : t[0].uses <= t[1].uses ? 0 : 1;
        if (t[w].key && !same0 && !same1) lost_++, t[w ^ 1].uses = (uint16_t)(t[w ^ 1].uses / 2 + 2);
        t[w] = {key, who, 1};
        Recipe& r = all_[at * kWays + w];
        r.prog.store(nullptr, std::memory_order_relaxed);
        r.n.store(0, std::memory_order_relaxed);
        r.prog.store(prog, std::memory_order_release);
        learning_ = &r, made_++;
        return true;
    }
    void end() { learning_ = nullptr; }
    bool learning() const { return learning_ != nullptr; }
    void note(const void* p, size_t bytes) {
        if (!learning_ || !p || !bytes) return;
        Recipe& r = *learning_;
        unsigned n = r.n.load(std::memory_order_relaxed);
        for (uintptr_t a = (uintptr_t)p & ~(uintptr_t)63, e = (uintptr_t)p + bytes; a < e; a += 64) {
            unsigned i = 0;
            while (i < n && r.line[i].load(std::memory_order_relaxed) != a) i++;
            if (i < n) continue;
            if (n == Recipe::kMost) {
                full_++;
                break;
            }
            r.line[n++].store(a, std::memory_order_relaxed);
        }
        r.n.store(n, std::memory_order_release);
    }
    /// (any thread) The program's list, null when it has none yet
    const Recipe* find(const void* prog) const {
        const Recipe* r = &all_[slot(prog) * kWays];
        for (unsigned w = 0; w < kWays; w++)
            if (r[w].prog.load(std::memory_order_acquire) == prog) return &r[w];
        return nullptr;
    }
    /// The heads of the lists it may have, ahead of find (and the first lines behind each)
    template <int Near = 3> void fetch_heads(const void* prog) const {
        const char* r = reinterpret_cast<const char*>(&all_[slot(prog) * kWays]);
        for (unsigned w = 0; w < kWays; w++) fetch<Near>(r + w * sizeof(Recipe));
        fetch<Near>(&tags_[slot(prog) * kWays]);
    }
    /// The list itself, two draws ahead of its use
    template <int Near = 3> void fetch_recipe(const void* prog) const {
        if (const Recipe* r = find(prog))
            for (size_t i = 64, e = 16 + 8 * (size_t)r->n.load(std::memory_order_relaxed); i < e; i += 64) fetch<Near>(reinterpret_cast<const char*>(r) + i);
        fetch<Near>(&tags_[slot(prog) * kWays]);
    }
    /// Its lines [from, to); how many
    template <int Near = 3> unsigned fetch_lines(const void* prog, unsigned from, unsigned to) const {
        const Recipe* r = find(prog);
        if (!r) return 0;
        const unsigned n = r->n.load(std::memory_order_acquire), e = n < to ? n : to;
        for (unsigned i = from; i < e; i++) fetch<Near>(reinterpret_cast<const void*>(r->line[i].load(std::memory_order_relaxed)));
        return e > from ? e - from : 0;
    }
    int64_t made_ = 0, full_ = 0, lost_ = 0, fetched_ = 0;

private:
    struct Tag {                   // (the noting thread's own, apart from the lists: read at each change of program)
        uint32_t key = 0;
        uint16_t who = 0, uses = 0;
    };
    static_assert(sizeof(Tag) == 8);
    /// A list is added to at its program's 2nd, 8th, 64th and 512th run, and every 4,096th after
    static bool again(uint16_t u) { return u == 2 || u == 8 || u == 64 || u == 512 || (u & 4095) == 0; }

    std::unique_ptr<Recipe[]> all_{new Recipe[((size_t)1 << kBits) * kWays]()};
    std::unique_ptr<Tag[]> tags_{new Tag[((size_t)1 << kBits) * kWays]()};
    Recipe* learning_ = nullptr;
    const void* last_ = nullptr;
    uint32_t last_serial_ = 0;
};

/// Where the look ahead stands in a recording's stream: two draws past the replay. Ops (the caller's reading of the stream):
///   bool next(const uint8_t*& p, Op& op)   the op at p, p moved past it; false: the stream (or what may be looked at of it) ends there
template <class Reader>
class Cursor {
public:
    static constexpr unsigned kFirst = 20;           // (the lines fetched right before the draw before it; the rest right after that one)
    static constexpr int kSteps = 48;                // (ops looked at for a draw at most: a long run of state is caught up with later)

    void reset() { at_ = nullptr, n_ = 0, prog_ = nullptr; }
    /// The replay stands at a draw (or dispatch), whose program is prog and after which the stream goes on at p
    void step(Table& t, const uint8_t* p, const void* prog) {
        if (n_) n_--, q_[0] = q_[1], q_[1] = nullptr;
        else at_ = nullptr;
        if (!at_ || at_ < p) at_ = p, prog_ = prog, n_ = 0;
        for (int i = 0; n_ < 2 && i < kSteps; i++) {
            typename Reader::Op op;
            if (!Reader::next(at_, op)) break;
            if (op.prog) {
                if (op.prog != prog_) {   // (and the program object, 112 bytes, which the replay copies when it is bound)
                    prog_ = op.prog, t.fetch_recipe(prog_);
                    fetch(prog_), fetch(static_cast<const char*>(prog_) + 64), fetch(static_cast<const char*>(prog_) + 111);
                }
            } else if (op.draw)
                q_[n_++] = prog_;
        }
        now_ = n_ && q_[0] != prog ? q_[0] : nullptr;
        if (now_) t.fetched_ += t.fetch_lines(now_, 0, kFirst);
    }
    /// That draw is made
    void second(Table& t) {
        if (now_) t.fetched_ += t.fetch_lines(now_, kFirst, Recipe::kMost), now_ = nullptr;
    }
    const void* coming(int i) const { return i < n_ ? q_[i] : nullptr; }   // (the test's)

private:
    const uint8_t* at_ = nullptr;
    const void* prog_ = nullptr;
    const void* q_[2]{};
    const void* now_ = nullptr;
    int n_ = 0;
};

}   // namespace look_ahead
