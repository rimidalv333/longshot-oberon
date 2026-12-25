// GPU profile (vk_gprof.h): a query pool of timestamps per recording slot and command buffer (the recording's, and its upload one).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "note_writer.h"
#include "vk_gprof.h"
#include "vk_work.h"   // (after the others: its timestamps go through RX_VK_RECORDER with the commands around them)

namespace mkwvk {
namespace {

constexpr int kSlots = 48;                // (vk_replay.cpp's kRecordings)
constexpr uint32_t kQ = 2048;             // timestamps a command buffer can take in a recording
VkQueryPool pool = VK_NULL_HANDLE;
struct Span {
    std::string label;
    uint32_t qb = 0, qe = 0;              // (its timestamps: a run of a pass shares them with its neighbours)
    int items = 1;
    uint64_t bytes = 0;
    bool nested = false;                  // (a program's run inside a pass: counted by itself, not in the command buffer's total)
};
struct Stream {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    uint32_t base = 0;                    // (its first query)
    std::vector<Span> spans;
    uint32_t nq = 0;                      // (timestamps taken)
    uint32_t dirty = kQ;                  // (queries that may hold a result: the next use resets them; all of them before the first)
    int outer = -1;                       // (the open span)
    int run = -1;                         // (the open program run of the open pass, RX_VK_PASS_TIMING=2)
    uint64_t run_key = 0;
    struct Glue { uint32_t after; int line; const char* file; };
    std::vector<Glue> glue;               // (2026-12-23, TURBO8 / GL1: the commands between the spans: after how many spans, and where in the code)
};
struct Slot {
    Stream s[2];                          // (0: the recording's command buffer, 1: its upload command buffer)
    bool used = false, up_sent = false;
    int64_t present = 0;                  // (GF1: how many presents had been made when it began)
};
Slot slots[kSlots];
int cur = -1;
struct Agg {
    double ns = 0;
    int64_t n = 0, items = 0;
    uint64_t bytes = 0;
};
std::unordered_map<std::string, Agg> totals[2];   // label -> what its spans took, per command buffer kind
std::unordered_map<std::string, Agg> gaps;        // (TURBO5, DIAG1) "pass > barrier" -> the time between a span of the one kind and one of the other
std::unordered_map<std::string, Agg> gap_lines;   // (GL1) "vk_draw.cpp:120 vk_fsr3.cpp:80" -> the time between two spans with those commands there
double active_ns[2], sum_ns[2];                   // (the command buffers' first timestamp to last, and what their spans took)
int64_t recs[2], dropped;
int acc_frames = 0;

Stream* find(VkCommandBuffer cmd) {
    if (!pool || cur < 0 || !cmd) return nullptr;
    for (Stream& s : slots[cur].s)
        if (s.cmd == cmd) return &s;
    return nullptr;
}
uint32_t stamp(Stream& st, VkCommandBuffer cmd) {
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, pool, st.base + st.nq);
    return st.nq++;
}

} // namespace

// (TURBO5, DIAG1) the window: asked for (any thread), taken at a recording's start, so no recording is timed in part; its frames
static std::atomic<bool> window_wanted{false};
static bool window_now = false;
static int window_frames = 0, report_in = 0;
// (2026-12-23, TURBO8 / GF1) Two whole frames of each window, every span in its order, into a file beside the samples (ps5_gpu_frames.csv): what the GPU does after
// what, and so what could run beside what. RX_VK_DIAG's window only
static int64_t gf_presents = 0, gf_from = -1;   // (presents so far; the first of the two frames, -1: none wanted)
static int gf_place = 0;
static double gf_base = 0;                      // (the first span's start, by the GPU's clock in us)
static std::string gf_rows;
#ifdef __PROSPERO__
constexpr const char* kGpuFrameFile = "/app0/ps5_gpu_frames.csv";
#else
constexpr const char* kGpuFrameFile = "ps5_gpu_frames.csv";
#endif
static void gf_row(const Slot& s, int slot, int k, const Span& sp, double from_us, double to_us, const std::string& between) {
    if (gf_rows.empty()) gf_base = from_us, gf_rows.reserve(400000);
    if (gf_rows.size() > (3u << 20)) return;
    char b[160];
    snprintf(b, sizeof b, "%d,%lld,%d,%c,%d,%.2f,%.2f,%d,%llu,\"", gf_place, (long long)(s.present - gf_from), slot, k ? 'u' : 'm', sp.nested ? 1 : 0, from_us - gf_base, to_us - gf_base,
             sp.items, (unsigned long long)(sp.bytes >> 10));
    gf_rows += b, gf_rows += sp.label, gf_rows += "\",\"", gf_rows += between, gf_rows += "\"\n";
}
static void gf_write() {
    if (gf_rows.empty()) return;
    static bool fresh = true;
    std::thread([rows = std::exchange(gf_rows, std::string()), anew = std::exchange(fresh, false)] {
        FILE* f = fopen(kGpuFrameFile, anew ? "wb" : "ab");
        const char head[] = "place,frame,slot,cb,run,from_us,to_us,items,kb,what,before_it\n";
        const std::string all = (anew ? head : "") + rows;
        const bool ok = f && note_writer::write_whole(f, all.data(), all.size());   // (TURBO9: in one write)
        if (f) fclose(f);
        if (anew || !ok) logf("vk: two frames of the GPU's work in its order: %s %s (GF1, RX_VK_DIAG)", ok ? "in" : "not written to", kGpuFrameFile);
    }).detach();
}
static bool gprof_env() {
    static const bool on = [] {
        const char* a = getenv("RX_VK_PASS_TIMING");
        const char* b = getenv("RX_VK_GPU_PROFILE");
        return (a && atoi(a) != 0) || (b && atoi(b) != 0);
    }();
    return on;
}
bool gprof_on() { return gprof_env() || window_now; }
void gprof_window(bool on) { window_wanted.store(on, std::memory_order_relaxed); }
void gprof_report_soon() { report_in = 1; }
static int level() {
    static const int v = [] {
        const char* a = getenv("RX_VK_PASS_TIMING");
        return a ? atoi(a) : gprof_env() ? 1 : 2;   // (DIAG1's window: by program too)
    }();
    return v;
}
int gprof_level() { return gprof_on() ? level() : 0; }

void gprof_begin_recording(int slot, VkCommandBuffer cmd, VkCommandBuffer upload) {
    const bool was = window_now;
    window_now = window_wanted.load(std::memory_order_relaxed);   // (DIAG1)
    if (window_now && !was) gf_from = gf_presents + 2, gf_place++, gf_rows.clear();   // (GF1)
    if (!gprof_on()) cur = -1;
    g_gprof_glue = false;   // (GL1; on below)
    if (!gprof_on() || slot < 0 || slot >= kSlots) return;
    if (!pool) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = kSlots * 2 * kQ;
        if (vkCreateQueryPool(dev.device, &qi, nullptr, &pool) != VK_SUCCESS) return;
        if (gprof_env()) logf("vk: GPU pass timing on (RX_VK_PASS_TIMING=%d): every 600 presents the spans of GPU work are logged", level());
    }
    cur = slot;
    Slot& s = slots[slot];
    s.used = true, s.up_sent = false, s.present = gf_presents;
    for (int k = 0; k < 2; k++) {
        Stream& st = s.s[k];
        st.cmd = k ? upload : cmd;
        st.base = (uint32_t)(slot * 2 + k) * kQ;
        st.spans.clear();
        st.outer = st.run = -1;
        if (st.dirty) vkCmdResetQueryPool(st.cmd, pool, st.base, st.dirty);   // (an upload command buffer that is not sent resets nothing: its dirty stands)
        st.nq = 0;
        st.glue.clear();
    }
    g_gprof_glue = true;
}
/// (GL1) A command outside the timed spans, or into the upload command buffer meanwhile (which has spans of its own, but no word of which one this goes to)
void gprof_glue(const char* file, int line) {
    if (cur < 0) return;
    Stream& st = slots[cur].s[0];
    if (st.outer >= 0 || st.glue.size() >= 4096) return;
    const uint32_t after = (uint32_t)st.spans.size();
    for (size_t i = st.glue.size(); i-- > 0 && st.glue[i].after == after;)
        if (st.glue[i].line == line && st.glue[i].file == file) return;
    st.glue.push_back({after, line, file});
}
/// (GL1) "vk_draw.cpp:120 vk_fsr3.cpp:80": the commands noted after `from` spans and up to `to` of them
static std::string glue_label(const Stream& st, uint32_t from, uint32_t to) {
    std::string s;
    int n = 0;
    for (const Stream::Glue& g : st.glue) {
        if (g.after < from || g.after > to) continue;
        if (++n > 5) return s + " ...";
        const char* name = g.file;
        for (const char* c = g.file; *c; c++)
            if (*c == '/' || *c == '\\') name = c + 1;
        char b[80];
        snprintf(b, sizeof b, "%s%s:%d", s.empty() ? "" : " ", name, g.line);
        s += b;
    }
    return s.empty() ? "none of ours" : s;
}

void gprof_submitted(int slot, bool upload_sent) {
    if (!pool || slot < 0 || slot >= kSlots) return;
    slots[slot].up_sent = upload_sent;
}

bool gprof_begin(VkCommandBuffer cmd) {
    Stream* st = find(cmd);
    if (!st || st->outer >= 0 || st->nq + 4 > kQ) {
        if (st && st->outer < 0) dropped++;
        return false;
    }
    Span sp;
    sp.qb = stamp(*st, cmd);
    st->spans.push_back(std::move(sp));
    st->outer = (int)st->spans.size() - 1;
    return true;
}

void gprof_end(VkCommandBuffer cmd, const std::string& label, int items, uint64_t bytes) {
    Stream* st = find(cmd);
    if (!st || st->outer < 0) return;
    const uint32_t q = stamp(*st, cmd);
    if (st->run >= 0) st->spans[st->run].qe = q, st->run = -1;   // (the pass's last run ends with it)
    Span& sp = st->spans[st->outer];
    sp.qe = q, sp.label = label, sp.items = items, sp.bytes = bytes;
    st->outer = -1;
}

void gprof_run(VkCommandBuffer cmd, uint64_t key) {
    if (level() < 2) return;
    Stream* st = find(cmd);
    if (!st || st->outer < 0) return;
    if (st->run >= 0 && st->run_key == key) {
        st->spans[st->run].items++;
        return;
    }
    if (st->nq + 3 > kQ) return;
    const uint32_t q = stamp(*st, cmd);
    if (st->run >= 0) st->spans[st->run].qe = q;
    Span sp;
    char l[32];
    snprintf(l, sizeof l, "prog %016llx", (unsigned long long)key);
    sp.label = l, sp.qb = q, sp.nested = true;
    st->spans.push_back(std::move(sp));
    st->run = (int)st->spans.size() - 1, st->run_key = key;
}

void gprof_collect(int slot) {
    if (!pool || slot < 0 || slot >= kSlots) return;
    Slot& s = slots[slot];
    if (!s.used) return;
    s.used = false;
    const double period = dev.props.limits.timestampPeriod;
    for (int k = 0; k < 2; k++) {
        Stream& st = s.s[k];
        if (k == 0 || s.up_sent) st.dirty = st.nq;   // (the next use resets what this one wrote)
        if (st.spans.empty() || st.nq == 0 || (k && !s.up_sent)) {
            st.spans.clear();
            continue;
        }
        std::vector<uint64_t> t(st.nq);
        if (vkGetQueryPoolResults(dev.device, pool, st.base, st.nq, t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
            st.spans.clear();
            continue;
        }
        uint64_t first = UINT64_MAX, last = 0;
        double sum = 0;
        const Span* before = nullptr;   // (DIAG1: what lies between two spans, by what they are)
        const bool frame = !gprof_env() && gf_from >= 0 && s.present >= gf_from && s.present < gf_from + 2;   // (GF1)
        for (const Span& sp : st.spans) {
            if (sp.label.empty() || sp.qb >= st.nq || sp.qe >= st.nq || t[sp.qe] <= t[sp.qb]) continue;
            const double ns = (double)(t[sp.qe] - t[sp.qb]) * period;
            if (frame)
                gf_row(s, slot, k, sp, (double)t[sp.qb] * period / 1e3, (double)t[sp.qe] * period / 1e3,
                       before && !sp.nested && !k ? glue_label(st, (uint32_t)(before - st.spans.data()) + 1, (uint32_t)(&sp - st.spans.data())) : std::string());
            Agg& a = totals[k][sp.label];
            a.ns += ns, a.n++, a.items += sp.items, a.bytes += sp.bytes;
            if (sp.nested) continue;
            if (before && t[sp.qb] > t[before->qe]) {
                const auto kind = [](const std::string& s) { return s.compare(0, 8, "barrier ") ? s.substr(0, s.find(' ')) : std::string("barrier"); };
                Agg& g = gaps[kind(before->label) + " > " + kind(sp.label)];
                g.ns += (double)(t[sp.qb] - t[before->qe]) * period, g.n++;
                if (!k) {   // (GL1)
                    Agg& l = gap_lines[glue_label(st, (uint32_t)(before - st.spans.data()) + 1, (uint32_t)(&sp - st.spans.data()))];
                    l.ns += (double)(t[sp.qb] - t[before->qe]) * period, l.n++;
                }
            }
            before = &sp;
            sum += ns;
            first = std::min(first, t[sp.qb]), last = std::max(last, t[sp.qe]);
        }
        if (last > first) {
            active_ns[k] += (double)(last - first) * period;
            sum_ns[k] += sum;
            recs[k]++;
        }
        st.spans.clear();
    }
}

namespace {
std::mutex counts_mu;
std::map<std::string, int64_t> counts;
}
void gprof_count(const char* what, uint64_t key) {
    if (!gprof_on()) return;
    char b[160];
    snprintf(b, sizeof b, "%s, prog %016llx", what, (unsigned long long)key);
    std::lock_guard lk(counts_mu);
    counts[b]++;
}

/// (DIAG1) Once a present: the window's frames counted, and its report once they have all come back (the recordings' slots go round in ~3 frames)
void gprof_present() {
    gf_presents++;   // (GF1)
    if (gprof_env()) return;
    window_frames += window_now;
    if (report_in && ++report_in > 12) report_in = 0, gprof_report(0);
}
void gprof_report(int frames) {
    if (!pool || (frames && !gprof_env())) return;   // (0: DIAG1's own)
    acc_frames += frames;
    if (gprof_env() && acc_frames < 600) return;
    if (!gprof_env()) acc_frames = std::max(window_frames, 1), window_frames = 0, gf_write();   // (GF1)
    const double f = acc_frames, mb = 1048576.0;
    logf("vk: GPU pass timing, %d presents, per frame (each timestamp waits for the GPU to finish what came before it: spans add up to "
         "more than an unprofiled frame; read the shares):", acc_frames);
    logf("vk:   %.2f ms a frame in all (recordings' command buffers + upload command buffers; the present's blit to the window is not timed; "
         "the 'GPU time' line of an unprofiled run counts the first kind only)", (active_ns[0] + active_ns[1]) / f / 1e6);
    logf("vk:   recordings' command buffers: %.2f ms from the first timestamp to the last in %.1f a frame (%.2f ms in spans, %.2f ms "
         "between them: glue the spans do not name)", active_ns[0] / f / 1e6, recs[0] / f, sum_ns[0] / f / 1e6,
         (active_ns[0] - sum_ns[0]) / f / 1e6);
    logf("vk:   upload command buffers: %.2f ms in %.1f a frame (%.2f ms in spans, %.2f ms between them: texture uploads and "
         "decodes, the page table, glue)", active_ns[1] / f / 1e6, recs[1] / f, sum_ns[1] / f / 1e6,
         (active_ns[1] - sum_ns[1]) / f / 1e6);
    if (dropped) logf("vk:   %lld spans not timed (a command buffer's timestamps ran out)", (long long)dropped);
    {   // (DIAG1)
        std::vector<std::pair<std::string, Agg>> g(gaps.begin(), gaps.end());
        std::sort(g.begin(), g.end(), [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
        std::string s;
        for (size_t i = 0; i < g.size() && i < 8; i++) {
            char b[120];
            snprintf(b, sizeof b, "%s%s %.2f ms (%.0f of %.1f us)", s.empty() ? "" : "; ", g[i].first.c_str(), g[i].second.ns / f / 1e6,
                     g[i].second.n / f, g[i].second.ns / std::max<int64_t>(g[i].second.n, 1) / 1e3);
            s += b;
        }
        if (!s.empty()) logf("vk:   the time between spans, by the two beside it: %s", s.c_str());
        gaps.clear();
    }
    {   // (GL1)
        std::vector<std::pair<std::string, Agg>> g(gap_lines.begin(), gap_lines.end());
        std::sort(g.begin(), g.end(), [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
        for (size_t i = 0; i < g.size() && i < 16 && g[i].second.ns / f >= 5000; i++)
            logf("vk:     %7.3f ms  %5.1f x  %7.1f us  %s", g[i].second.ns / f / 1e6, g[i].second.n / f, g[i].second.ns / std::max<int64_t>(g[i].second.n, 1) / 1e3, g[i].first.c_str());
        gap_lines.clear();
    }
    struct Row {
        std::string name;
        int k;
        Agg a;
    };
    std::vector<Row> rows, cats, progs;
    std::map<std::string, Agg> by_cat[2];
    for (int k = 0; k < 2; k++)
        for (const auto& [label, a] : totals[k]) {
            if (label.compare(0, 5, "prog ") == 0) {
                progs.push_back({label, k, a});
                continue;
            }
            rows.push_back({label, k, a});
            Agg& c = by_cat[k][label.substr(0, label.find(' '))];
            c.ns += a.ns, c.n += a.n, c.items += a.items, c.bytes += a.bytes;
        }
    for (int k = 0; k < 2; k++)
        for (const auto& [name, a] : by_cat[k]) cats.push_back({name, k, a});
    const auto by_ns = [](const Row& a, const Row& b) { return a.a.ns > b.a.ns; };
    std::sort(cats.begin(), cats.end(), by_ns);
    std::sort(rows.begin(), rows.end(), by_ns);
    std::sort(progs.begin(), progs.end(), by_ns);
    logf("vk:   by kind (cb: m = recordings' command buffers, u = upload ones; items: draws of a pass, copies of a copy batch):");
    for (const Row& c : cats)
        logf("vk:     %c %-9s %7.3f ms %5.1f%%  %7.1f spans  %8.1f items  %7.2f MB  %7.1f us a span", c.k ? 'u' : 'm', c.name.c_str(),
             c.a.ns / f / 1e6, 100.0 * c.a.ns / std::max(active_ns[c.k], 1.0), c.a.n / f, c.a.items / f, c.a.bytes / f / mb,
             c.a.ns / std::max<int64_t>(c.a.n, 1) / 1e3);
    const size_t most_rows = gprof_env() ? 25 : 12, most_progs = gprof_env() ? 20 : 8, most_counts = gprof_env() ? 15 : 6;   // (DIAG1: short)
    logf("vk:   the %zu spans that took the most (ms a frame, spans a frame, us a span, items a frame, MB a frame):", most_rows);
    for (size_t i = 0; i < rows.size() && i < most_rows; i++) {
        const Row& r = rows[i];
        logf("vk:   %c %7.3f ms  %6.1f x  %7.1f us  %8.1f items  %6.2f MB  %s", r.k ? 'u' : 'm', r.a.ns / f / 1e6, r.a.n / f,
             r.a.ns / std::max<int64_t>(r.a.n, 1) / 1e3, r.a.items / f, r.a.bytes / f / mb, r.name.c_str());
    }
    if (!progs.empty()) {
        logf("vk:   the %zu programs whose runs of draws took the most (RX_VK_PASS_TIMING=2: a timestamp at each change of program):", most_progs);
        for (size_t i = 0; i < progs.size() && i < most_progs; i++) {
            const Row& r = progs[i];
            logf("vk:   %7.3f ms  %6.1f runs  %7.1f us a run  %8.1f draws  %6.2f us a draw  %s", r.a.ns / f / 1e6, r.a.n / f,
                 r.a.ns / std::max<int64_t>(r.a.n, 1) / 1e3, r.a.items / f, r.a.ns / std::max<int64_t>(r.a.items, 1) / 1e3,
                 r.name.c_str());
        }
    }
    {   // (PASSEND1)
        std::lock_guard lk(counts_mu);
        std::vector<std::pair<int64_t, std::string>> most;
        for (const auto& [what, n] : counts) most.push_back({n, what});
        std::sort(most.rbegin(), most.rend());
        if (!most.empty()) logf("vk:   passes ended by a rule of the renderer's own (a frame, the %zu most):", most_counts);
        for (size_t i = 0; i < most.size() && i < most_counts; i++) logf("vk:   %7.1f x  %s", most[i].first / f, most[i].second.c_str());
        counts.clear();
    }
    for (auto& t : totals) t.clear();
    active_ns[0] = active_ns[1] = sum_ns[0] = sum_ns[1] = 0;
    recs[0] = recs[1] = dropped = 0;
    acc_frames = 0;
}

} // namespace mkwvk
