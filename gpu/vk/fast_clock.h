// (2026-12-22, TURBO5 / CK1) std::chrono::steady_clock's nanoseconds without a system call. On the console clock_gettime is one, about 0.8 us
// each (826 ns on a PS5 Pro: PS5_Mariachii, docs/platform-facts.md), and the replay read it some two hundred times a frame for its
// own counters. There this is the time stamp counter, scaled as QueryPerformanceCounter has it (host/posix/windows.h), from
// CLOCK_MONOTONIC's start. For times measured with this function at both ends: a deadline handed to a wait stays steady_clock's
#pragma once

#include <chrono>
#include <cstdint>
#if defined(__PROSPERO__)
#include <windows.h>
#endif

namespace mkwvk {
inline int64_t steady_ns() {
#if defined(__PROSPERO__)
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return c.QuadPart;
#else
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
inline std::chrono::steady_clock::time_point steady_now() {
    return std::chrono::steady_clock::time_point(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(steady_ns())));
}
} // namespace mkwvk
