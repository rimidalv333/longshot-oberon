// (2026-12-21, TURBO1 Phase 1) Same-CCX Parallel Pre-Resolve + Serial Recorder Emission.
// Architecture:
//   1. render_thread runs a fast dry scan over a command buffer stretch (between WAIT_EVENT/END),
//      taking only K = (workers + 1) NvnState snapshots (e.g. 3 x 27 KB = 81 KB, fitting in L2)
//      and collecting draw op pointers + wave-local UB update ranges.
//   2. K threads (render_thread + workers pinned to the same Zen 2 CCX / 4 MB L3 via RX_VK_PAR_RESOLVE_PIN)
//      resolve each draw's Program, Targets, Pipeline, Descriptors (banks, UBOs, SSBOs, Textures, Samplers),
//      and Vertex/Index BufferRefs purely READ-ONLY into per-worker reusable flat bump arenas.
//      Zero Vulkan calls, zero locks, zero global mutations, zero .bss arrays!
//   3. render_thread then executes normal replay() in exact stream order, consuming each PreResolvedDraw
//      and blasting pre-resolved descriptors/pipelines/VBs straight into vk_recorder.h's ring.
//      Any draw that needs a slow-path mutation (new texture upload, new pipeline, UB overlay, miss)
//      falls back seamlessly to normal draw() — zero split render passes, zero GPU penalty.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

#include <vulkan/vulkan.h>

namespace mkwvk {
struct Program;
struct Texture;
struct NvnState;
}   // namespace mkwvk

namespace mkwvk::par_resolve {

inline void cpu_pause() {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    _mm_pause();
#endif
}

struct BankPatch {
    uint32_t buf_idx = 0;    // index into worker arena's bufs[] slice (relative to draw's buf_off)
    uint32_t bytes_off = 0;  // offset into worker arena's bank_bytes[]
    uint32_t bytes_len = 0;
    uint8_t is_c2 = 0;
    uint8_t nvn_stage = 0;
    uint64_t bind_gen = 0;
};

struct C1Patch {
    uint32_t buf_idx = 0;
    const void* stage_ptr = nullptr;   // const Stage*
};

struct SnapPatch {
    uint32_t buf_idx = 0;
    uint64_t gpu_addr = 0;
    uint64_t size = 0;
    uint8_t is_ubo = 0;
};

struct WrittenSsbo {
    uint64_t base = 0;
    uint64_t size = 0;
    uint64_t guest = 0;
    uint64_t prog_key = 0;
    uint8_t bare = 0;
    uint8_t wide = 0;
    uint8_t is_meter = 0;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceSize off = 0;
    uint64_t meter_delta = 0;
    uint64_t meter_n = 0;
};

struct DepthSampleRef {
    Texture* tex = nullptr;
    uint32_t img_idx = 0;   // relative to draw's img_off
};

struct ResolvedWrite {
    uint32_t dst_binding = 0;
    uint32_t count = 0;
    VkDescriptorType type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uint32_t slice_off = 0;   // relative to draw's buf_off / img_off
};

struct ResolvedVb {
    VkBuffer buf[16]{};
    VkDeviceSize off[16]{};
    VkDeviceSize size[16]{};
    VkDeviceSize stride[16]{};
    uint64_t vaddr[16]{};
    uint64_t vsize[16]{};
    uint32_t vstride_key[16]{};
    uint8_t valid = 0;
    uint8_t complete = 1;
};

struct ResolvedIb {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceSize off = 0;
    uint64_t size = 0;
    uint8_t valid = 0;
};

/// Compact per-draw resolution record produced read-only by a worker thread.
/// Slices live inside the owning WorkerArena (valid for the duration of one wave).
struct PreResolvedDraw {
    const uint8_t* op = nullptr;   // stream op pointer (must match exact draw op)
    int worker_id = -1;

    // Stage 1: Program & Pipeline (independent of descriptor validity!)
    const Program* cp = nullptr;
    void* pe = nullptr;   // opaque PipeEntry* (PipeEntry lives in vk_draw.cpp's unnamed namespace)
    VkPipeline pl = VK_NULL_HANDLE;
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    uint8_t types[8]{};
    uint8_t prog_ok = 0;
    uint8_t pipe_ok = 0;

    // Stage 2: Full Descriptor Resolution (valid iff desc_ok == 1)
    uint8_t desc_ok = 0;
    uint8_t unbindable_image = 0;
    uint8_t desc_texs_fragile = 0;
    uint8_t desc_fp_dummy = 0;
    uint8_t has_meter = 0;

    uint32_t writes_off = 0, writes_n = 0;
    uint32_t bufs_off = 0, bufs_n = 0;
    uint32_t imgs_off = 0, imgs_n = 0;
    uint32_t banks_off = 0, banks_n = 0;
    uint32_t c1_off = 0, c1_n = 0;
    uint32_t snaps_off = 0, snaps_n = 0;
    uint32_t wssbo_off = 0, wssbo_n = 0;
    uint32_t sampled_off = 0, sampled_n = 0;
    uint32_t depth_off = 0, depth_n = 0;
    uint32_t desc_tex_off = 0, desc_tex_n = 0;
    uint32_t desc_fp_off = 0, desc_fp_n = 0;

    // Stage 3: Vertex / Index buffer bindings
    uint32_t vb_idx = UINT32_MAX;
    ResolvedIb ib{};
};

/// Per-worker reusable bump arenas (zero mallocs once warmed up; cleared each wave).
struct WorkerArena {
    std::vector<ResolvedWrite> writes;
    std::vector<VkDescriptorBufferInfo> bufs;
    std::vector<VkDescriptorImageInfo> imgs;
    std::vector<BankPatch> banks;
    std::vector<uint8_t> bank_bytes;
    std::vector<C1Patch> c1s;
    std::vector<SnapPatch> snaps;
    std::vector<WrittenSsbo> wssbos;
    std::vector<const Texture*> sampled;
    std::vector<DepthSampleRef> depth_samples;
    std::vector<const Texture*> desc_texs;
    std::vector<uint64_t> desc_fp;
    std::vector<ResolvedVb> vbs;

    // Per-chunk dedup scratch (reset each wave; skips redundant descriptor & bank work on adjacent draws).
    const Program* prev_cp = nullptr;
    uint64_t prev_bind_gen = UINT64_MAX;
    uint64_t prev_bank_gen[2][8]{};
    uint32_t prev_bank_off[2][8]{};
    uint32_t prev_bank_len[2][8]{};

    // Per-worker wave telemetry (summed serially on render_thread after join; zero atomic contention).
    uint32_t st_miss_prog = 0;
    uint32_t st_miss_same = 0;
    uint32_t st_miss_img = 0;
    uint32_t st_miss_ub = 0;
    uint32_t st_miss_buf = 0;
    uint32_t st_miss_tex = 0;

    void clear() {
        writes.clear();
        bufs.clear();
        imgs.clear();
        banks.clear();
        bank_bytes.clear();
        c1s.clear();
        snaps.clear();
        wssbos.clear();
        sampled.clear();
        depth_samples.clear();
        desc_texs.clear();
        desc_fp.clear();
        vbs.clear();
        prev_cp = nullptr;
        prev_bind_gen = UINT64_MAX;
        std::memset(prev_bank_gen, 0xFF, sizeof prev_bank_gen);
        std::memset(prev_bank_off, 0, sizeof prev_bank_off);
        std::memset(prev_bank_len, 0, sizeof prev_bank_len);
        st_miss_prog = st_miss_same = st_miss_img = st_miss_ub = st_miss_buf = st_miss_tex = 0;
    }

    void reserve_initial() {
        writes.reserve(4096);
        bufs.reserve(8192);
        imgs.reserve(4096);
        banks.reserve(1024);
        bank_bytes.reserve(256u << 10);
        c1s.reserve(512);
        snaps.reserve(1024);
        wssbos.reserve(512);
        sampled.reserve(2048);
        depth_samples.reserve(256);
        desc_texs.reserve(4096);
        desc_fp.reserve(4096);
        vbs.reserve(1024);
    }
};

struct UbRange {
    uint64_t lo = 0, hi = 0;
};

struct WaveMeta {
    uint64_t reg_gen = 0;
    uint64_t samp_gen = 0;
    uint64_t dgen = 0;
    uint64_t wgen = 0;
    uint32_t tex_epoch = 0;
    uint64_t ub_gen = 0;
    uint64_t bind_stamp = 0;
    uint64_t ubs_min_lo = UINT64_MAX;
    uint64_t ubs_max_hi = 0;
    bool ds_layouts = false;
    bool overlap2_snap = false;
    bool slotgen_on = false;
    const UbRange* ubs = nullptr;   // sorted, merged disjoint [lo, hi) ranges (ub_updates + in-wave writes)
    size_t ubs_n = 0;

    bool ub_touches(uint64_t addr, uint64_t n) const {
        if (!n || !ubs_n) return false;
        const uint64_t hi = addr + n;
        if (hi <= ubs_min_lo || addr >= ubs_max_hi) return false;
        // Sorted disjoint ranges => ubs[i].hi is strictly increasing. Find first range with hi > addr.
        size_t lo_i = 0, hi_i = ubs_n;
        while (lo_i < hi_i) {
            const size_t mid = lo_i + ((hi_i - lo_i) >> 1);
            if (ubs[mid].hi <= addr) lo_i = mid + 1;
            else hi_i = mid;
        }
        return lo_i < ubs_n && ubs[lo_i].lo < hi;
    }
};

/// Active wave visible to render_thread during serial replay().
struct ActiveWave {
    const PreResolvedDraw* draws = nullptr;
    size_t count = 0;
    size_t cursor = 0;
    const WorkerArena* arenas = nullptr;
    int num_arenas = 0;
    WaveMeta meta{};

    const PreResolvedDraw* take(const uint8_t* op) {
        if (!draws || !op || cursor >= count) return nullptr;
        // Fast path: exact stream order match!
        if (draws[cursor].op == op) return &draws[cursor++];
        // Bounded lookahead if earlier draws were skipped by render_enabled / raster_discard.
        const size_t lim = std::min(count, cursor + 64);
        for (size_t i = cursor + 1; i < lim; i++) {
            if (draws[i].op == op) {
                cursor = i + 1;
                return &draws[i];
            }
        }
        return nullptr;
    }
};

/// Persistent Same-CCX Worker Pool with hybrid spin-then-sleep wake (< 2 us latency during active frames).
class WorkerPool {
public:
    static constexpr int kMaxWorkers = 4;

    using TaskFn = void (*)(int worker_id, void* ctx);

    void start(int num_workers, std::function<void(int)> thread_init) {
        if (started_) return;
        nworkers_ = std::clamp(num_workers, 1, kMaxWorkers);
        started_ = true;
        for (int i = 0; i < nworkers_; i++) {
            threads_.emplace_back([this, i, thread_init] {
                if (thread_init) thread_init(i + 1);
                worker_loop(i + 1);
            });
            threads_.back().detach();
        }
    }

    int worker_count() const { return nworkers_; }
    bool started() const { return started_; }

    /// Runs fn(0, ctx) on calling thread while workers 1..active run fn(id, ctx) in parallel.
    /// Every worker acknowledges each wave generation via its own cache-line-aligned done_gen_ slot,
    /// establishing a direct 1-to-1 release-acquire edge with zero shared RMW contention and ensuring
    /// no lagging worker can ever observe the next wave's fn_/ctx_/active_workers_ before finishing.
    void dispatch_and_join(int total_chunks, TaskFn fn, void* ctx) {
        const int active = std::min(total_chunks - 1, nworkers_);
        if (active <= 0) {
            fn(0, ctx);
            return;
        }
        fn_ = fn;
        ctx_ = ctx;
        active_workers_ = active;
        const uint64_t next_gen = gen_.load(std::memory_order_relaxed) + 1;
        gen_.store(next_gen, std::memory_order_release);
        if (sleeping_.load(std::memory_order_acquire) > 0) {
            std::lock_guard lk(mu_);
            cv_.notify_all();
        }
        // Calling thread executes chunk 0 immediately!
        fn(0, ctx);
        // Wait for every worker to publish done_gen_ == next_gen (short spin, then yield).
        for (int i = 0; i < nworkers_; i++) {
            for (int spin = 0; done_gen_[i].v.load(std::memory_order_acquire) < next_gen; spin++) {
                if (spin < 512) cpu_pause();
                else std::this_thread::yield();
            }
        }
    }

private:
    struct alignas(64) DoneSlot {
        std::atomic<uint64_t> v{0};
    };

    void worker_loop(int worker_id) {
        uint64_t seen = 0;
        for (;;) {
            uint64_t g = gen_.load(std::memory_order_acquire);
            if (g == seen) {
                // Spin briefly (~40 us) to stay hot between back-to-back waves in the same frame.
                const auto t0 = std::chrono::steady_clock::now();
                for (int spin = 0; (g = gen_.load(std::memory_order_acquire)) == seen; spin++) {
                    if (spin < 256) {
                        cpu_pause();
                    } else {
                        if (std::chrono::steady_clock::now() - t0 >= std::chrono::microseconds(40)) break;
                        cpu_pause();
                    }
                }
                if (g == seen) {
                    sleeping_.fetch_add(1, std::memory_order_acq_rel);
                    std::unique_lock lk(mu_);
                    cv_.wait(lk, [&] { return gen_.load(std::memory_order_acquire) != seen; });
                    sleeping_.fetch_sub(1, std::memory_order_release);
                    g = gen_.load(std::memory_order_acquire);
                }
            }
            seen = g;
            if (worker_id <= active_workers_) fn_(worker_id, ctx_);
            done_gen_[worker_id - 1].v.store(g, std::memory_order_release);
        }
    }

    bool started_ = false;
    int nworkers_ = 0;
    std::vector<std::thread> threads_;
    alignas(64) std::atomic<uint64_t> gen_{0};
    alignas(64) DoneSlot done_gen_[kMaxWorkers]{};
    alignas(64) std::atomic<int> sleeping_{0};
    int active_workers_ = 0;
    TaskFn fn_ = nullptr;
    void* ctx_ = nullptr;
    std::mutex mu_;
    std::condition_variable cv_;
};

/// Stats accumulated per 600 presents.
struct Stats {
    int64_t waves = 0;
    int64_t draws_total = 0;
    int64_t draws_prog_hit = 0;
    int64_t draws_pipe_hit = 0;
    int64_t draws_desc_hit = 0;
    int64_t draws_vb_hit = 0;
    int64_t miss_prog = 0;
    int64_t miss_same = 0;
    int64_t miss_img = 0;
    int64_t miss_ub = 0;
    int64_t miss_buf = 0;
    int64_t miss_tex = 0;
    int64_t miss_inval = 0;
    int64_t verify_checks = 0;
    int64_t verify_mismatches = 0;
    int64_t dry_ns = 0;
    int64_t par_ns = 0;
};

}   // namespace mkwvk::par_resolve
