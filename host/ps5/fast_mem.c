/* (2026-12-20, FM1) memcmp and bcmp of this executable's own, 32 bytes at a time (AVX2), for every caller linked into it: the
   renderer (its per-draw state and constant compares, vk_texture.cpp's change checks), Mesa's RADV, linked into the title whole
   (PS5_Vulkan tools/radv-link.sh), the host, and the game's own memcmp calls of 16 bytes and more, which host/nn_libc.c gives to
   the host's. The console's memcmp, imported from libSceLibcInternal, compares a byte at a time: 5 to 6 times slower than this
   (PS5_Mariachii's measurement, docs/platform-facts.md and docs/lessons-from-lichii.md; its platform/ps5/fast_mem.cpp is where
   the idea is from). The names are bound here by hidden aliases: a title that defined libc's names as global symbols would
   export them, and the title converter refuses exports (radv-link.sh keeps its own bound names local the same way).
   Written anew for this project: the same results as memcmp's (the difference of the first unequal bytes, as unsigned
   chars), no byte read past either end. HOS_FAST_MEMCMP=0 (longshot_env.txt): a byte at a time, as the console's, for an A/B
   on one build; read once the env file is (hos_main.c). GPL-3.0-or-later. */
#include <immintrin.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int fast_memcmp_on = 1;   /* (until the env file is read: the fast one) */

/* (hos_main.c, once longshot_env.txt is read) 1: 32 bytes at a time, 0: a byte at a time (HOS_FAST_MEMCMP=0) */
int hos_fast_mem_env(void) {
    const char *e = getenv("HOS_FAST_MEMCMP");
    const int on = !(e && e[0] == '0' && !e[1]);
    __atomic_store_n(&fast_memcmp_on, on, __ATOMIC_RELAXED);
    return on;
}
int hos_fast_memcmp_on(void) { return __atomic_load_n(&fast_memcmp_on, __ATOMIC_RELAXED); }

/* (no_builtin: the compiler must not make a call to memcmp or bcmp of a loop here, which would be this function again) */
__attribute__((no_builtin("memcmp", "bcmp"), noinline)) static int bytes_compare(const unsigned char *a, const unsigned char *b,
                                                                                   size_t n) {
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    return 0;
}

__attribute__((no_builtin("memcmp", "bcmp"), target("avx2"), visibility("hidden"))) int longshot_memcmp(const void *pa, const void *pb,
                                                                                                         size_t n) {
    const unsigned char *a = (const unsigned char *)pa, *b = (const unsigned char *)pb;
    if (__builtin_expect(!__atomic_load_n(&fast_memcmp_on, __ATOMIC_RELAXED), 0)) return bytes_compare(a, b, n);
    size_t i = 0;
    for (; i + 64 <= n; i += 64) {   /* (two 32-byte compares a step, one test) */
        const __m256i x0 = _mm256_loadu_si256((const __m256i *)(a + i)), y0 = _mm256_loadu_si256((const __m256i *)(b + i));
        const __m256i x1 = _mm256_loadu_si256((const __m256i *)(a + i + 32)), y1 = _mm256_loadu_si256((const __m256i *)(b + i + 32));
        const __m256i same = _mm256_and_si256(_mm256_cmpeq_epi8(x0, y0), _mm256_cmpeq_epi8(x1, y1));
        if ((unsigned)_mm256_movemask_epi8(same) != 0xffffffffu) break;   /* (which of the two: below) */
    }
    for (; i + 32 <= n; i += 32) {
        const __m256i x = _mm256_loadu_si256((const __m256i *)(a + i)), y = _mm256_loadu_si256((const __m256i *)(b + i));
        const unsigned m = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(x, y));
        if (m != 0xffffffffu) {
            const unsigned k = (unsigned)__builtin_ctz(~m);
            return (int)a[i + k] - (int)b[i + k];
        }
    }
    for (; i + 8 <= n; i += 8) {
        uint64_t x, y;
        __builtin_memcpy(&x, a + i, 8);
        __builtin_memcpy(&y, b + i, 8);
        if (x != y) {
            const unsigned k = (unsigned)__builtin_ctzll(x ^ y) >> 3;   /* (little-endian: the lowest address the lowest byte) */
            return (int)a[i + k] - (int)b[i + k];
        }
    }
    for (; i < n; i++)
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    return 0;
}

#ifdef __PROSPERO__
__asm__(".globl memcmp\n.hidden memcmp\n.set memcmp, longshot_memcmp\n"
        ".globl bcmp\n.hidden bcmp\n.set bcmp, longshot_memcmp\n");
#endif
