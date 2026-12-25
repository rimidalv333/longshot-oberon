// (2026-12-23, TURBO9 / NW1) Small additions to files, made by a thread of their own (_tools/tests/note_writer_test.cpp). No Vulkan here.
//
// What play teaches an install (a pipeline it had not met, a compute program's first dispatch) is a few bytes at the end of a file. They were written and
// flushed right there, on the thread that replays the game's commands, at the first draw or dispatch of its kind. On the console a write into the title's
// folder takes tens of ms however small it is, and waits behind whatever else is being written there: a bomb's first explosion stood still for most of a
// second (turbo8.log). Here the bytes are kept, and a thread adds what came together within a second to its file: each file's in one call, in the order it
// was given
#pragma once

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace note_writer {

/// All n bytes at the end of f (open for writing), in as few calls as the system takes. The C library cuts them into pieces of 4 KB, each as slow on the
/// console as the whole is, and byte by byte where the file has no buffer
inline bool write_whole(FILE* f, const void* data, size_t n) {
    size_t off = 0;
#ifndef _WIN32
    if (fflush(f)) return false;
    const int fd = fileno(f);
    while (off < n) {
        const ssize_t w = ::write(fd, static_cast<const char*>(data) + off, n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        off += (size_t)w;
    }
#endif
    if (off < n && fwrite(static_cast<const char*>(data) + off, 1, n - off, f) != n - off) return false;
    return fflush(f) == 0;
}

class Writer {
public:
    /// begin: the thread's first call (its name); told: after each round, how many additions, their bytes, how long the writes took and whether all are there
    Writer(int gather_ms, void (*begin)(), void (*told)(int adds, size_t bytes, double ms, bool ok)) : gather_ms_(gather_ms), begin_(begin), told_(told) {}
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    /// (any thread) n bytes for the end of f, which stays open for good
    void add(FILE* f, const void* data, size_t n) {
        std::lock_guard lk(mu_);
        Part* p = nullptr;
        for (Part& q : held_)
            if (q.f == f) p = &q;
        if (!p) held_.push_back({f, {}}), p = &held_.back();
        p->bytes.append(static_cast<const char*>(data), n);
        adds_++;
        if (!started_) started_ = true, std::thread([this] { run(); }).detach();
        wake_.notify_one();
    }
    /// (any thread but its own) all that was added before is in its file, or ms have gone by
    bool drain(int ms) {
        std::unique_lock lk(mu_);
        hurry_ = true;
        wake_.notify_one();
        const bool done = idle_.wait_for(lk, std::chrono::milliseconds(ms), [this] { return held_.empty() && !busy_; });
        if (held_.empty()) hurry_ = false;
        return done;
    }

private:
    struct Part {
        FILE* f;
        std::string bytes;
    };
    [[noreturn]] void run() {
        if (begin_) begin_();
        std::vector<Part> now;
        std::unique_lock lk(mu_);
        for (;;) {
            wake_.wait(lk, [this] { return !held_.empty(); });
            wake_.wait_for(lk, std::chrono::milliseconds(gather_ms_), [this] { return hurry_; });   // (a new place teaches dozens in a moment)
            now.swap(held_), busy_ = true, hurry_ = false;
            const int adds = std::exchange(adds_, 0);
            lk.unlock();
            const auto t0 = std::chrono::steady_clock::now();
            size_t bytes = 0;
            bool ok = true;
            for (const Part& p : now) bytes += p.bytes.size(), ok = write_whole(p.f, p.bytes.data(), p.bytes.size()) && ok;
            now.clear();
            if (told_) told_(adds, bytes, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), ok);
            lk.lock();
            busy_ = false;
            if (held_.empty()) idle_.notify_all();
        }
    }

    const int gather_ms_;
    void (*const begin_)();
    void (*const told_)(int, size_t, double, bool);
    std::mutex mu_;
    std::condition_variable wake_, idle_;
    std::vector<Part> held_;
    int adds_ = 0;
    bool started_ = false, busy_ = false, hurry_ = false;
};

}   // namespace note_writer
