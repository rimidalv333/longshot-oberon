// (2026-12-22, TURBO5 / FBATCH4) RX_VK_FB_PACK: the mesh fallback's draws side by side in one records' buffer, the game's indirect ones among
// them. Where everything goes; the rules alone, no Vulkan (_tools/tests/fallback_pack_vk_test.cpp: with the shader, on a software driver;
// fallback_batch_test.cpp: with the renderer's own recording too).
//
// FBATCH1 batches the direct mesh draws. The indirect ones, the game's foliage, stayed alone: 49 a frame outdoors whatever is in view
// (turbo3.log, proffineretry.log: 29,400 in 600 frames), a third of them with nothing to draw. Alone, one is a pass ended and eight barriers
// around four or five little pieces of work, each waiting for the one before: ~60 us of the GPU (Dec 16's reports: 9 ms for 148 such draws),
// 3 ms a frame. Two things are different here:
//  - a draw's header is made by a compute shader (shaders/meshfb_pack.comp), which reads the game's count where it lies. No fill, no
//    copies, no update: a draw alone waits three times instead of eight (four with a task stage), and the L2 cache stays (GB1).
//  - most of them wait for one another as the direct ones do, and run side by side. They could not because nobody knows how much
//    one writes: its workgroups are counted on the GPU, and what those output only shows once they have run. So the shader deals the buffer
//    out: to each draw what its workgroups can fill at most, if that fits for all of them; else a share by what the program's workgroups
//    came to lately, and after the mesh stages it looks whether each kept to its own. One that did not may have written into its
//    neighbour's, so then (a camera cut, a new place) the sizes are dealt again, exact now, and the mesh stages run a second time. Nothing
//    is drawn wrong either way. The CPU is told what each batch came to a few frames later, and puts no more together than the buffer
//    holds with room to spare; a program it has not heard of yet has a batch of its own, the whole buffer, as before.
//
// The buffer in a batch (words): a slot of 16 a draw (the fallback's 8-word header, its task stage's dispatch, and the shader's notes), the
// batch's number, from kFirst up the direct draws' task payloads, then their records (their most is known here), and all the rest for the
// indirect ones'. (Records only ever run on upwards, past a share too small: nothing but records lies behind them.)
#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>

namespace mkwvk::fallback_pack {

// (meshfb_pack.comp has the same)
constexpr uint32_t kMost = 16, kSlot = 16, kFirst = 1024;
constexpr uint32_t kDispatch = 5, kTaskDispatch = 8;   // (words of a slot: the mesh stage's dispatch, MESH_FALLBACK_DISPATCH_WORD; the task stage's)
constexpr uint32_t kIndirect = 1, kTasks = 2;          // (a row's kind)
constexpr uint32_t kToldWords = 40, kAgain = 1, kCut = 2;
/// The buffer is this much longer than the fallback's own area: a slot's records may reach as far past it as the slot's header lies
/// past the buffer's start (the mesh stage's own check counts from the header)
constexpr uint32_t kTail = 1024;
static_assert(kMost * kSlot + 8 <= kFirst && kMost * kSlot <= kTail && 4 + 2 * kMost <= kToldWords);

struct Row {
    uint32_t kind = 0;
    uint32_t words = 1;    // a record's (fallback_record_words)
    uint32_t most = 1;     // a mesh workgroup's records' at most (fallback_vertices_per_workgroup * words)
    uint32_t groups = 0;   // a direct draw's workgroups; an indirect one's at most
    uint32_t record = 0;   // its first record, where the CPU knows it (all but the indirect ones without a task stage)
    uint32_t per = 1;      // a workgroup's words by what they came to lately
    uint32_t args[2]{};    // where an indirect one's count is: an address
};
struct Table {   // (a batch as the shader reads it)
    uint32_t n = 0, first = 0, end = 0, seq = 0;
    uint32_t pad[4]{};
    Row row[kMost];
};
static_assert(sizeof(Row) == 32 && sizeof(Table) == 32 + 32 * kMost);

struct Draw {
    bool indirect = false, task = false;
    uint32_t words = 1, most = 1;
    uint32_t groups = 0;   // (Row's)
    uint64_t bound = 0;    // a direct draw's records' words at most
    uint32_t payload = 0;  // its task payloads' words, if they are in the buffer too: before all records, in the draws' order from kFirst up
    uint64_t args = 0;
    uint64_t program = 0;
    bool dealt() const { return indirect && !task; }   // (the shader gives it its place)
};

constexpr uint32_t slot(uint32_t i) { return i * kSlot; }
/// Where slot i's record n is
constexpr uint64_t record_at(uint32_t i, uint32_t words, uint32_t n) { return slot(i) + 8 + (uint64_t)n * words; }
/// The first record of slot i that begins at `at` or after it
constexpr uint32_t record_from(uint32_t i, uint32_t words, uint32_t at) { return (at - (slot(i) + 8) + words - 1) / words; }

/// What programs' indirect draws came to lately, told by the GPU a few frames later
class Learned {
public:
    void told(uint64_t program, uint32_t words, uint32_t records, uint32_t groups) {
        if (!groups) return;
        const uint64_t all = (uint64_t)records * words;
        One& o = by_[program];
        // (the most of late: an older one fades, a 64th a time)
        o.per = std::max<uint64_t>((all + groups - 1) / groups, o.per - o.per / 64);
        o.all = std::max<uint64_t>(all, o.all - o.all / 64);
    }
    /// A workgroup's words, for its share: half as much again as lately; its most if not seen yet
    uint32_t per(uint64_t program, uint32_t most) const {
        const auto it = by_.find(program);
        return it == by_.end() ? most : (uint32_t)std::clamp<uint64_t>(it->second.per + it->second.per / 2, 1, most);
    }
    /// A draw's words, to choose who shares a batch: half as much again as lately. One not heard of yet is given a batch of its own
    uint64_t all(uint64_t program) const {
        const auto it = by_.find(program);
        return it == by_.end() ? kUnseen : it->second.all + it->second.all / 2;
    }
    size_t programs() const { return by_.size(); }
    static constexpr uint64_t kUnseen = 1ull << 40;

private:
    struct One {
        uint64_t per = 0, all = 0;
    };
    std::unordered_map<uint64_t, One> by_;
};

/// What a batch may come to in all, of the buffer: the rest is for draws that grow
constexpr uint64_t share(uint32_t area) { return (uint64_t)area / 8 * 5; }

/// The batch's table; area: the buffer's words, its header's included. false: the direct draws do not fit
inline bool plan(const Draw* d, uint32_t n, uint32_t area, uint32_t seq, const Learned& l, Table& t) {
    if (!n || n > kMost) return false;
    uint64_t at = kFirst;
    for (uint32_t i = 0; i < n; i++) at += d[i].payload;
    if (at > area) return false;
    for (uint32_t i = 0; i < n; i++) {
        Row& r = t.row[i];
        r = Row{};
        r.kind = (d[i].indirect ? kIndirect : 0) | (d[i].task ? kTasks : 0);
        r.words = std::max(1u, d[i].words), r.most = std::max(1u, d[i].most), r.groups = d[i].groups;
        r.args[0] = (uint32_t)d[i].args, r.args[1] = (uint32_t)(d[i].args >> 32);
        if (d[i].dealt()) {
            r.per = l.per(d[i].program, r.most);
            continue;
        }
        r.record = record_from(i, r.words, (uint32_t)at);
        at = n == 1 ? at : record_at(i, r.words, r.record) + d[i].bound;   // (one alone has it all: the mesh stage's own check is its end)
        if (at > area) return false;
    }
    t.n = n, t.first = (uint32_t)at, t.end = area, t.seq = seq;
    return true;
}

} // namespace mkwvk::fallback_pack
