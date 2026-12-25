/* (longshot) Profile-guided builds (RX_PGO=gen, recomp/build.py): what clang's -fprofile-instr-generate needs, in place of compiler-rt's
   profile library, which this toolchain lacks. The counters sit in sections .lprfc/.lprfd/.lprfn; this writes them in LLVM's raw
   format for llvm-profdata.
   HOS_PGO=<path>: every 500 ms, if <path>.reset exists the counters are cleared, and if <path>.dump exists they are written to <path>;
   each file is deleted when done. So a run can leave out the loading.
   The renderer module has a copy of its own (RX_VK_PGO=gen: the counters are each module's own), which reads RX_VK_PGO_FILE
   instead (-DPGO_ENV, below). After ProjectReLink (https://github.com/pixl27/ProjectReLink).
   On Linux the counters are in the ELF sections __llvm_prf_cnts/__llvm_prf_data/__llvm_prf_names, whose ends the linker names
   (__start_/__stop_), and the Win32 calls below are host/posix's. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int __llvm_profile_runtime = 0;

#ifdef _WIN32
#pragma section(".lprfc$A", read, write)
#pragma section(".lprfc$Z", read, write)
#pragma section(".lprfd$A", read, write)
#pragma section(".lprfd$Z", read, write)
#pragma section(".lprfn$A", read)
#pragma section(".lprfn$Z", read)
__declspec(allocate(".lprfc$A")) __attribute__((used, aligned(8))) char pgo_cnt_a[8] = {0};
__declspec(allocate(".lprfc$Z")) __attribute__((used, aligned(8))) char pgo_cnt_z[8] = {0};
__declspec(allocate(".lprfd$A")) __attribute__((used, aligned(8))) char pgo_dat_a[72] = {0};
__declspec(allocate(".lprfd$Z")) __attribute__((used, aligned(8))) char pgo_dat_z[72] = {0};
__declspec(allocate(".lprfn$A")) __attribute__((used)) const char pgo_nam_a[1] = {0};
__declspec(allocate(".lprfn$Z")) __attribute__((used)) const char pgo_nam_z[1] = {0};
#define PGO_CNT_BEGIN (pgo_cnt_a + 8)
#define PGO_CNT_END pgo_cnt_z
#define PGO_DAT_BEGIN (pgo_dat_a + sizeof pgo_dat_a)
#define PGO_DAT_END pgo_dat_z
#define PGO_NAM_BEGIN (pgo_nam_a + 1)
#define PGO_NAM_END pgo_nam_z
#else
/* (weak and hidden, as compiler-rt declares them: this module's own sections, and a module with nothing counted still links) */
extern char __start___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_cnts[] __attribute__((weak, visibility("hidden")));
extern char __start___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern char __stop___llvm_prf_data[] __attribute__((weak, visibility("hidden")));
extern const char __start___llvm_prf_names[] __attribute__((weak, visibility("hidden")));
extern const char __stop___llvm_prf_names[] __attribute__((weak, visibility("hidden")));
#define PGO_CNT_BEGIN __start___llvm_prf_cnts
#define PGO_CNT_END __stop___llvm_prf_cnts
#define PGO_DAT_BEGIN __start___llvm_prf_data
#define PGO_DAT_END __stop___llvm_prf_data
#define PGO_NAM_BEGIN __start___llvm_prf_names
#define PGO_NAM_END __stop___llvm_prf_names
#endif

/* (raw format 10 for clang 22 and older, a Linux system's: 64-byte records, no uniform counter fields in the header; 11 after.
   (base PS5) clang 18, the console's: format 9, the header without the vtables' two fields (LLVM 19 added them)) */
#if defined(__clang_major__) && __clang_major__ <= 18
enum { DATA_SIZE = 64, RAW_VERSION = 9 };
#define RAW_VERSION_11_FIELDS 0
#define RAW_NO_VTABLES 1
#elif defined(__clang_major__) && __clang_major__ <= 22
enum { DATA_SIZE = 64, RAW_VERSION = 10 };
#define RAW_VERSION_11_FIELDS 0
#else
enum { DATA_SIZE = 72, RAW_VERSION = 11 };
#define RAW_VERSION_11_FIELDS 1
#endif

static void pgo_write(const char *path) {
    const char *cb = PGO_CNT_BEGIN, *ce = PGO_CNT_END, *db = PGO_DAT_BEGIN, *de = PGO_DAT_END, *nb = PGO_NAM_BEGIN, *ne = PGO_NAM_END;
    const uint64_t ndata = (uint64_t)(de - db) / DATA_SIZE, ncnt = (uint64_t)(ce - cb) / 8, nnames = (uint64_t)(ne - nb);
    const uint64_t header[] = {
        0xff6c70726f667281ULL,        /* magic: \xfflprofr\x81 */
        RAW_VERSION,                  /* (11: the format llvm-profdata 24 reads; 10 for clang 22) */
        0,                            /* binary ids */
        ndata, 0, ncnt, 0,
        0, 0,                         /* bitmap */
#if RAW_VERSION_11_FIELDS
        0, 0, 0,                      /* uniform counters */
#endif
        nnames,
        (uint64_t)(uintptr_t)cb - (uint64_t)(uintptr_t)db,   /* CountersDelta */
        (uint64_t)0,                  /* BitmapDelta */
        (uint64_t)(uintptr_t)nb,      /* NamesDelta */
#ifndef RAW_NO_VTABLES
        0, 0,                         /* vtables */
#endif
        2,                            /* ValueKindLast (IPVK_Last) */
    };
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(header, sizeof header, 1, f);
    char *copy = malloc((size_t)(de - db));
    memcpy(copy, db, (size_t)(de - db));
#ifdef _WIN32
    /* (the records' pointers to their counters are 32 bits in a COFF image, the rest zero, and the counters come first: negative.
       In an ELF image they are 64 bits already) */
    for (uint64_t i = 0; i < ndata; i++) {
        int32_t rel;
        memcpy(&rel, copy + i * DATA_SIZE + 16, 4);
        const int64_t wide = rel;
        memcpy(copy + i * DATA_SIZE + 16, &wide, 8);
    }
#endif
    fwrite(copy, 1, (size_t)(de - db), f);
    free(copy);
    fwrite(cb, 1, (size_t)(ce - cb), f);
    fwrite(nb, 1, (size_t)nnames, f);
    static const char zero[8];
    fwrite(zero, 1, (size_t)(-(int64_t)nnames & 7), f);
    fclose(f);
}

/* (2026-12-23, TURBO10) HOS_PGO_PLAY=1: nothing to do by hand. The counts start anew once the game's world has been drawn for a while (120 frames of 800 draws and
   more), and the file is written after every 45 seconds that had play in them, beside the last one and then into its place: play, close the game whenever you like, and
   copy the file. The renderer tells the draws of each frame it shows (gpu/vk/vk_replay.cpp frame_times_present) */
static volatile LONG pgo_frames;
void hos_pgo_draws(int draws) {
    if (draws >= 800) InterlockedIncrement(&pgo_frames);
}
#ifdef __PROSPERO__
void hos_ps5_klog_now(const char *fmt, ...);
#define PGO_SAY hos_ps5_klog_now
#else
#define PGO_SAY(...) ((void)fprintf(stderr, __VA_ARGS__), (void)fputc('\n', stderr))
#endif
static void pgo_play_step(const char *path) {
    static int counting, times;
    static LONG frames;
    static ULONGLONG since;
    const LONG n = pgo_frames;
    const ULONGLONG now = GetTickCount64();
    if (!counting) {
        if (n < 120) return;
        memset(PGO_CNT_BEGIN, 0, (size_t)(PGO_CNT_END - PGO_CNT_BEGIN));
        counting = 1, frames = n, since = now;
        PGO_SAY("[ps5] profile: counting from here on; written to %s every 45 s of play (HOS_PGO_PLAY)", path);
        return;
    }
    if (now - since < 45000 || n - frames < 200) return;
    char fresh[MAX_PATH];
    snprintf(fresh, sizeof fresh, "%s.new", path);
    pgo_write(fresh);
    if (rename(fresh, path) != 0) remove(path), rename(fresh, path);
    since = GetTickCount64(), frames = n, times++;
    PGO_SAY("[ps5] profile: written, %d so far (%ld frames of play, %llu ms to write): play on, or close the game and copy %s", times, (long)n, (unsigned long long)(since - now), path);
}
static DWORD WINAPI pgo_thread(void *arg) {
    const char *path = arg;
    const char *const e = getenv("HOS_PGO_PLAY");
    const int play = e && atoi(e) != 0;
    char dump[MAX_PATH], reset[MAX_PATH];
    snprintf(dump, sizeof dump, "%s.dump", path);
    snprintf(reset, sizeof reset, "%s.reset", path);
    for (;;) {
        Sleep(500);
        if (GetFileAttributesA(reset) != INVALID_FILE_ATTRIBUTES) {
            memset(PGO_CNT_BEGIN, 0, (size_t)(PGO_CNT_END - PGO_CNT_BEGIN));
            DeleteFileA(reset);
        }
        if (GetFileAttributesA(dump) != INVALID_FILE_ATTRIBUTES) {
            pgo_write(path);
            DeleteFileA(dump);
        }
        if (play) pgo_play_step(path);
    }
    return 0;
}

/* (the renderer's copy reads a variable of its own, recomp/build.py: -DPGO_ENV="RX_VK_PGO_FILE") */
#ifndef PGO_ENV
#define PGO_ENV "HOS_PGO"
#endif
static volatile LONG pgo_started;
static void pgo_start_now(void) {
    const char *e = getenv(PGO_ENV);
    if (e && !InterlockedExchange(&pgo_started, 1)) CreateThread(NULL, 0, pgo_thread, _strdup(e), 0, NULL);
}
__attribute__((constructor)) static void pgo_start(void) { pgo_start_now(); }
/* (base PS5: the env file is read after the constructors, host/hos_main.c calls this once it is) */
void hos_pgo_start(void) {
    pgo_start_now();
    if (getenv(PGO_ENV)) {
        void hos_ps5_klog_now(const char *fmt, ...);
        hos_ps5_klog_now("[ps5] profile: the renderer's counters go to %s when %s.dump is put beside it (%s.reset clears them)",
                         getenv(PGO_ENV), getenv(PGO_ENV), getenv(PGO_ENV));
    }
}
