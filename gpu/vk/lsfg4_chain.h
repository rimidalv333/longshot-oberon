// (2026-12-20, LSG6) The chain of Lossless Scaling 3.3's frame generation (LSFG 4) as a list of steps over pictures, for
// vk_lossless.cpp, which runs it. Shaders 401..432 of the player's own Lossless.dll, as Direct3D 11
// bytecode (dxbc_spirv.h makes them SPIR-V); nothing of the DLL is here, only the order in which its shaders are run and the
// sizes of the pictures between them. Worked out for this renderer from the DLL's own driving code, run with a stand-in
// Direct3D context; the DLL's "UI detection" (shaders 427..431) is left out: the frames given are the 3D without its HUD.
//
// The picture is made smaller by `scale` (Lossless Scaling's "flow scale") and halved again and again: `levels` sizes, the
// smallest at least 2 pixels on its short side after one more halving. At each, the new frame's features (four pictures, kept
// for the next frame); then from the smallest size to the largest, the motion between the two frames both ways (each
// starting from the one found a size smaller), a second motion at the three largest sizes, and four maps of what each frame
// shows of the other; at last the frame between them. GPL-3.0-or-later.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace lsfg4 {

enum Format : uint8_t { kRGBA8, kRG16F, kR16F };
enum : int { kNone = -1, kBefore = -2, kNow = -3, kMade = -4 };   // (pictures that are not the chain's own)

struct Picture {
    uint32_t w = 1, h = 1;
    Format format = kRGBA8;
    bool kept = false;   // (two copies: this frame's, read at age 0, and the frame before's, at age 1)
};
struct Read {
    int picture = kNone;
    int age = 0;
};
struct Step {
    uint16_t shader = 0;
    uint8_t constants = 0;   // 0 none; 1 the new frame's; 2 the made frame's (its time, 0.5)
    std::vector<Read> in;    // (in the shader's texture registers' order; kNone: nothing bound there)
    std::vector<int> out;    // (in its UAV registers' order)
    uint32_t groups[2] = {1, 1};
    bool features = false;   // (part of reading a new frame: done even when no frame is made)
};
struct Chain {
    uint32_t width = 0, height = 0, flow_w = 0, flow_h = 0;
    int levels = 0;
    std::vector<Picture> pictures;
    std::vector<Step> steps;
};

constexpr int kMostLevels = 10;
constexpr int kFineLevels = 3;   // (the sizes the second motion is looked for at)

/// The sizes the chain works at for a flow picture of fw x fh: the DLL's rule
inline int levels_for(uint32_t fw, uint32_t fh) {
    int l = kMostLevels;
    const double shortest = (double)std::min(fw, fh);
    while (l > 0 && std::ceil(shortest / std::pow(2.0, l + 1)) < 2.0) l--;
    return l;
}

/// The chain for frames of w x h, motion looked for at `scale` of their size. False: too small (under 256 lines at that scale)
inline bool describe(uint32_t w, uint32_t h, float scale, Chain& c) {
    c = Chain{};
    c.width = w, c.height = h;
    c.flow_w = (uint32_t)std::floor((float)w * scale), c.flow_h = (uint32_t)std::floor((float)h * scale);
    c.levels = levels_for(c.flow_w, c.flow_h);
    if (c.levels < 7) return false;
    const auto up = [](uint32_t v, uint32_t d) { return (v + d - 1) / d; };
    const auto sw = [&](int n) { return std::max(1u, up(c.flow_w, 1u << n)); };   // (the width and height n halvings down)
    const auto sh = [&](int n) { return std::max(1u, up(c.flow_h, 1u << n)); };
    const auto picture = [&](int n, Format f, bool kept = false) {
        c.pictures.push_back({sw(n), sh(n), f, kept});
        return (int)c.pictures.size() - 1;
    };
    const auto pictures = [&](int count, int n, Format f = kRGBA8, bool kept = false) {
        std::vector<int> v;
        for (int i = 0; i < count; i++) v.push_back(picture(n, f, kept));
        return v;
    };
    const auto reads = [](std::initializer_list<std::vector<int>> groups, int age = 0) {
        std::vector<Read> r;
        for (const auto& g : groups)
            for (int p : g) r.push_back({p, age});
        return r;
    };
    // (most steps: one thread for each pixel of their first output; local sizes 8x8, or 8x4 for the motion's)
    const auto step = [&](uint16_t shader, std::vector<Read> in, std::vector<int> out, uint32_t gx, uint32_t gy) -> Step& {
        Step& s = c.steps.emplace_back();
        s.shader = shader, s.in = std::move(in), s.out = std::move(out), s.groups[0] = gx, s.groups[1] = gy;
        return s;
    };
    const auto at8x8 = [&](int n) { return std::array<uint32_t, 2>{up(sw(n), 8), up(sh(n), 8)}; };
    const auto at8x4 = [&](int n) { return std::array<uint32_t, 2>{up(sw(n), 8), up(sh(n), 4)}; };
    const int L = c.levels;

    // The new frame at each size. The DLL keeps a copy of each frame for the made one; here the made frame reads the two frames
    // given, as 3.1's does, and the copy is written where the made frame goes later (saves two full pictures: 16 MB at 1080p)
    std::vector<int> sizes;
    for (int k = 0; k < 7; k++) sizes.push_back(picture(k, kRGBA8));
    {
        std::vector<int> out{kMade};
        out.insert(out.end(), sizes.begin(), sizes.end());
        Step& s = step(401, {{kNow, 0}}, out, up(w, 64), up(h, 64));
        s.constants = 1, s.features = true;
    }
    if (L > 7) {   // (sizes 7 to 9; an output past the last size is a picture nothing reads)
        std::vector<int> out;
        for (int k = 7; k < 10; k++) out.push_back(picture(k, kRGBA8));
        for (int k = 7; k < L; k++) sizes.push_back(out[k - 7]);
        step(402, {{sizes[6], 0}}, out, up(sw(6), 8), up(sh(6), 8)).features = true;
    }

    // Its features at each size, from the smallest
    std::vector<std::vector<int>> features(L);
    for (int k = L - 1; k >= 0; k--) {
        const auto g1 = at8x8(k + 1), g2 = at8x8(k + 2);
        const std::vector<int> a = pictures(2, k + 1), b = pictures(2, k + 1), m = pictures(2, k + 1);
        step(416, reads({{sizes[k]}}), a, g1[0], g1[1]).features = true;
        step(417, reads({a}), b, g1[0], g1[1]).features = true;
        step(418, reads({a, b}), m, g1[0], g1[1]).features = true;
        const std::vector<int> d = pictures(4, k + 2), e = pictures(4, k + 2);
        step(419, reads({m}), d, g2[0], g2[1]).features = true;
        step(420, reads({m, d}), e, g2[0], g2[1]).features = true;
        features[k] = pictures(4, k + 2, kRGBA8, true);
        step(421, reads({e}), features[k], g2[0], g2[1]).features = true;
    }

    // The motion, from the smallest size to the largest; each way, from the frame before to this one (1) and back (2)
    const auto both = [&](int k, bool back) {   // (the two frames' features: from, then to)
        std::vector<Read> r = reads({features[k]}, back ? 0 : 1);
        const std::vector<Read> s = reads({features[k]}, back ? 1 : 0);
        r.insert(r.end(), s.begin(), s.end());
        return r;
    };
    std::array<int, 2> flow{kNone, kNone}, second{kNone, kNone};   // (H1/H2 and I1/I2: the coarser size's)
    std::array<int, 4> shown{kNone, kNone, kNone, kNone};          // (K1..K4)
    for (int k = L - 1; k >= 0; k--) {
        const auto g = at8x4(k + 2), gh = at8x4(k + 3);
        std::array<int, 2> new_flow{};
        for (int way = 0; way < 2; way++) {
            std::vector<Read> in = both(k, way == 1);
            in.push_back({flow[way], 0});
            const std::vector<int> t1 = pictures(3, k + 2);
            step(405, in, t1, g[0], g[1]);
            const std::vector<int> t2 = pictures(4, k + 3), t3 = pictures(4, k + 3), t4 = pictures(4, k + 3), t5 = pictures(4, k + 3);
            step(406, reads({t1}), t2, gh[0], gh[1]);
            step(407, reads({t2}), t3, gh[0], gh[1]);
            step(408, reads({t3}), t4, gh[0], gh[1]);
            step(409, reads({t4}), t5, gh[0], gh[1]);
            const std::vector<int> t6 = pictures(4, k + 2);
            step(432, reads({t5}), t6, g[0], g[1]);
            new_flow[way] = picture(k + 2, kRG16F);
            std::vector<Read> fin = reads({t6});
            fin.push_back({flow[way], 0});
            step(410, fin, {new_flow[way]}, g[0], g[1]);
        }
        flow = new_flow;
        if (k < kFineLevels) {
            std::array<int, 2> new_second{};
            for (int way = 0; way < 2; way++) {
                std::vector<Read> in = both(k, way == 1);
                in.push_back({second[way], 0});
                const std::vector<int> t1 = pictures(4, k + 2);
                step(411, in, t1, g[0], g[1]);
                const std::vector<int> t2 = pictures(4, k + 3), t3 = pictures(4, k + 3), t4 = pictures(4, k + 3);
                step(412, reads({t1}), t2, gh[0], gh[1]);
                step(413, reads({t2}), t3, gh[0], gh[1]);
                step(414, reads({t3}), t4, gh[0], gh[1]);
                const std::vector<int> t5 = pictures(4, k + 2);
                step(432, reads({t4}), t5, g[0], g[1]);
                new_second[way] = picture(k + 2, kRG16F);
                std::vector<Read> fin = reads({t5});
                fin.push_back({second[way], 0});
                step(415, fin, {new_second[way]}, g[0], g[1]);
            }
            second = new_second;
        }
        std::array<int, 4> new_shown{};
        for (int way = 0; way < 2; way++) {
            std::vector<Read> in = both(k, way == 1);
            in.push_back({flow[way], 0});
            in.push_back({k < kFineLevels ? second[way] : kNone, 0});
            const std::vector<int> t1 = pictures(2, k + 2);
            step(422, in, t1, g[0], g[1]);
            const std::vector<int> t2 = pictures(2, k + 3), t3 = pictures(2, k + 3), t4 = pictures(2, k + 3);
            step(423, reads({t1}), t2, gh[0], gh[1]);
            step(424, reads({t2}), t3, gh[0], gh[1]);
            step(425, reads({t3}), t4, gh[0], gh[1]);
            const std::vector<int> t5 = pictures(4, k + 2);   // (two of its four outputs read: the others are nothing's)
            std::vector<Read> r = reads({t4});
            r.push_back({kNone, 0}), r.push_back({kNone, 0});
            step(432, r, t5, g[0], g[1]);
            new_shown[way] = picture(k + 2, kR16F), new_shown[way + 2] = picture(k + 2, kR16F);
            step(426, {{t5[0], 0}, {t5[1], 0}, {shown[way], 0}, {shown[way + 2], 0}}, {new_shown[way], new_shown[way + 2]}, g[0], g[1]);
        }
        shown = new_shown;
    }
    const int j1 = picture(2, kR16F), j2 = picture(2, kR16F);
    step(403, {{second[0], 0}, {second[1], 0}, {shown[2], 0}, {shown[3], 0}}, {j1, j2}, up(w, 64), up(h, 64));

    // The frame between the two: the two frames, both motions both ways, the four maps, the two at a quarter, and no UI mask
    Step& made = step(404,
                      {{kBefore, 0}, {kNow, 0}, {flow[0], 0}, {flow[1], 0}, {second[0], 0}, {second[1], 0}, {shown[0], 0}, {shown[1], 0},
                       {shown[2], 0}, {shown[3], 0}, {j1, 0}, {j2, 0}, {kNone, 0}},
                      {kMade}, up(w, 16), up(h, 16));
    made.constants = 2;
    return true;
}

/// What each shader binds (constants, samplers, textures, UAVs), to check a DLL's shaders against before they are used
struct Shape {
    uint16_t id;
    uint8_t constants, samplers, reads, writes;
};
constexpr Shape kShapes[] = {
    {401, 1, 1, 1, 8}, {402, 0, 1, 1, 3}, {403, 0, 2, 4, 2}, {404, 1, 2, 13, 1}, {405, 0, 2, 9, 3}, {406, 0, 1, 3, 4}, {407, 0, 1, 4, 4},
    {408, 0, 1, 4, 4}, {409, 0, 1, 4, 4}, {410, 0, 2, 5, 1}, {411, 0, 2, 9, 4}, {412, 0, 1, 4, 4}, {413, 0, 1, 4, 4}, {414, 0, 1, 4, 4},
    {415, 0, 2, 5, 1}, {416, 0, 1, 1, 2}, {417, 0, 1, 2, 2}, {418, 0, 1, 4, 2}, {419, 0, 1, 2, 4}, {420, 0, 1, 6, 4}, {421, 0, 1, 4, 4},
    {422, 0, 2, 10, 2}, {423, 0, 1, 2, 2}, {424, 0, 1, 2, 2}, {425, 0, 1, 2, 2}, {426, 0, 2, 4, 2}, {432, 0, 1, 4, 4},
};

} // namespace lsfg4
