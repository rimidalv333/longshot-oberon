// (2026-12-22, TURBO5 / AN1) Work that one thread leaves to a helper, in order, and can take back. No Vulkan (the queue alone:
// _tools/tests/note_queue_test.cpp). vk_temporal.cpp's actor notes use it (RX_VK_ACTOR_THREAD).
//
// The replay thread puts an item in a short ring and goes on. The helper looks at the ring every so often (150 us)
// while there is work and does what it finds. finish() is where all of it has to be done: what the helper has not come to
// yet is done there and then, by the thread that asks. Nobody is ever woken, so the replay thread makes no system call for
// any of this, and a helper that gets no time costs no more than the work done in place did.
// The items are done one at a time, in the order they were put, whichever thread does them (each under mu_).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace mkwvk {

template <class Item, uint32_t kSize>
class NoteQueue {
    static_assert(kSize && (kSize & (kSize - 1)) == 0, "a power of two");

public:
    using Work = void (*)(const Item& item, bool helper);   // (helper: the thread that looks, not one that finishes)
    explicit NoteQueue(Work work) : work_(work), ring_(new Item[kSize]) {}

    /// (one thread, always the same) an item to be done after those put before it. A full ring is finished first
    void put(const Item& item) {
        const uint64_t t = put_.load(std::memory_order_relaxed);
        if (t - done_seen_ >= kSize) {
            done_seen_ = done_.load(std::memory_order_acquire);
            if (t - done_seen_ >= kSize) {
                full_.fetch_add(1, std::memory_order_relaxed);
                finish();
                done_seen_ = t;
            }
        }
        ring_[t & (kSize - 1)] = item;
        put_.store(t + 1, std::memory_order_release);
    }

    /// (any thread) returns once all that was put before is done
    void finish() {
        const uint64_t want = put_.load(std::memory_order_acquire);
        if (done_.load(std::memory_order_acquire) >= want) return;
        // (the helper lets go after the item it is at. Where it was taken off its core with one half done, the lock is waited for)
        wanted_.store(true, std::memory_order_relaxed);
        int spins = 0;
        while (!mu_.try_lock()) {
            if (done_.load(std::memory_order_acquire) >= want) {
                wanted_.store(false, std::memory_order_relaxed);
                return;
            }
            if (++spins >= 2000) {
                mu_.lock();
                break;
            }
            relax();
        }
        uint64_t d = done_.load(std::memory_order_relaxed), n = 0;
        for (; d < want; d++, n++) {
            work_(ring_[d & (kSize - 1)], false);
            done_.store(d + 1, std::memory_order_release);
        }
        wanted_.store(false, std::memory_order_relaxed);
        mu_.unlock();
        taken_back_.fetch_add(n, std::memory_order_relaxed);
    }

    /// (the helper) does what there is, or part of it when another thread wants to finish; how many
    uint32_t look() {
        uint32_t n = 0;
        while (done_.load(std::memory_order_relaxed) != put_.load(std::memory_order_acquire) && !wanted_.load(std::memory_order_relaxed)) {
            std::lock_guard lk(mu_);   // (an item at a time: finish() never waits for more than one)
            const uint64_t d = done_.load(std::memory_order_relaxed);
            if (d == put_.load(std::memory_order_acquire)) break;
            work_(ring_[d & (kSize - 1)], true);
            done_.store(d + 1, std::memory_order_release);
            n++;
        }
        return n;
    }

    struct Counts {
        uint64_t put, taken_back, full;
    };
    Counts counts() const {   // (since the start)
        return {put_.load(std::memory_order_relaxed), taken_back_.load(std::memory_order_relaxed), full_.load(std::memory_order_relaxed)};
    }

private:
    static void relax() {
#if defined(__x86_64__) || defined(_M_X64)
        _mm_pause();
#endif
    }

    const Work work_;
    const std::unique_ptr<Item[]> ring_;
    alignas(64) std::atomic<uint64_t> put_{0};   // (the putting thread's line)
    uint64_t done_seen_ = 0;
    alignas(64) std::atomic<uint64_t> done_{0};  // (written under mu_)
    std::atomic<bool> wanted_{false};
    std::mutex mu_;
    std::atomic<uint64_t> taken_back_{0}, full_{0};
};

} // namespace mkwvk
