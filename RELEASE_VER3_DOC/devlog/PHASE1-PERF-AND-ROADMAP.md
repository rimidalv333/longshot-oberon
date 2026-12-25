# Longshot Oberon: Phase 1 CPU/GPU Audit, Fixes & Multi-Mode Roadmap (2026-12-02)

Entry point for the post-2026-12-01 work. Supersedes the FG-only loop in `HANDOVER-START-HERE-2026-12-01-NIGHT.md` with an ordered, measurement-driven plan across all three presentation targets:

1. **Phase 1 (Built now):** Universal zero-fidelity-loss CPU/GPU optimizations that benefit every mode.
2. **Phase 2 (Next test):** Unlocked 60 FPS gate test (target: >= 55 fps minimum in Market, the first forest, the village, the open field without hitches).
3. **Phase 3 (If unlocked cannot hold >= 55 fps everywhere):** Scrap `fg_synth3.comp` heuristics and wire HUD-less `hud.scenes[cur]` + existing `FL1`/`HB2`/`HC1`/`CG4` into the already-compiled **AMD FidelityFX FSR 3.1 Frame Interpolation** (`vk_fsr3fi.cpp`, memory-guarded, `RX_VK_FG_LOWLAT` off), plus fix `dlss_actor` depth/culling.
4. **Phase 4 (Baseline / fallback):** Rock-solid 30 FPS locked (`HOS_PERF_30=1`, 2-vblank hardware flip rate) + clean depth-aware shutter motion blur (~0.4 ms GPU) using existing FSR 3.1 motion vectors.

Nothing committed or pushed. Shader stamp verified untouched: `2ad58d0865030a27`. No shader rebuild (`build_fg_shaders.sh`) needed for Phase 1.

---

## 1. Baseline Numbers (from `declogs/49.log`, `36.log`, `37.log`, `47.log`, `54.log`)

Unlocked gameplay windows in `declogs/49.log` (draws >= 300):

| Draw bucket | Windows | Median FPS | Replay Submit | `draw` (`desc`/`cmd`/`prog`) | `dispatch` | `QSub` | GPU Time |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1,000–1,500 | 8 | 54.7 | 11.48 ms | 6.89 (2.65 / 1.58 / 1.08) | 1.44 ms | 1.25 ms | 12.3 ms |
| 1,500–2,000 | 12 | 48.4 | 14.80 ms | 8.63 (3.38 / 2.09 / 1.37) | 1.57 ms | 2.83 ms | 13.6 ms |
| 2,000–2,500 | 40 | 39.2 | 18.46 ms | 9.79 (3.94 / 2.28 / 1.64) | 1.73 ms | 3.69 ms | 16.6 ms |
| 2,500–3,732 | 18 | 33.8 (min 27.6) | 21.13 ms (max 23.4) | 11.68 (4.70 / 2.72 / 1.79) | 1.92 ms | 4.11 ms | 19.6 ms |

Key bottleneck findings from the logs & codebase audit:
- **GPU has room for 60 FPS once FG (~2.7 ms) is off and fallback barriers/occlusion are fixed:** 12.3–19.6 ms in `49.log` included ~2.7 ms of FG and ~10.6 ms of compute dispatches + barriers + inter-span stalls (`1.log` pass timing).
- **CPU replay + synchronous AGC submits are the real unlocked limiter:**
  - `batched submits`: ~846 flushes per 120 presents (~7.1 flushes/frame, averaging 1.5 CBs/flush; 723 of 846 from `FR_OTHER` / `batch_gpu_idle()`).
  - `radv/ps5 submissions`: `agc_ms = 550–1,099 ms` and `suspend_ms = 1,579–1,896 ms` per 10 s; `QSub` = 3.7–5.0 ms/frame when unlocked.
  - `RX_VK_OCC_QUERIES=0` is still hardcoded in `host/hos_main.c` (`ps5_env_defaults`), and `RX_VK_TASK_NOOCCL` was still active in `47.log`/`49.log` — disabling both hardware occlusion culling and meshlet occlusion culling even after `OQ1` + `NG1` (`nongg`) resolved the village gate hang.
  - `RX_VK_RECORDER=thread` sleeps ~8,863 times per 10 s (~2,068 sleeps < 200 us) because `kPartsSpin = 10 us` ignored `RX_VK_RECORDER_SPIN_US` in `parts` mode, and runs unpinned across PS5's split 2x4 MB L3 CCXs (`0xff` vs `0x1f00`).
  - `fallback_record()` emitted 4 separate `vkCmdFillBuffer` calls, 4–5 nuclear `full_barrier(cmd)` calls (flushing RDNA2 CB/DB caches), an uncached `vkGetBufferDeviceAddress`, and redundant compute/graphics `bind_descriptors` on every sub-draw (`fallback_sub = 0..15`).
  - `BufferRef::address` was always returned as `0` from `gpu_buffer_bind()`, forcing ~150–300 `vkGetBufferDeviceAddress` calls/frame in `actor_motion()` and `fallback_record()`.

---

## 2. Phase 1 Changes Implemented (Dev Tree, Backed Up to `_port1125b\before_p1\`)

All 5 modified C/C++ translation units compile-checked with PS5 clang (`check.py`): **rc 0 on all 5**. Zero new VRAM allocations, zero `.bss` growth, zero stamped files touched.

| Tag | Files | What changed | Switch / default |
|---|---|---|---|
| **OCM1** | `host/game_menu.c`, `gpu/vk/vk_replay.cpp` | Menu-safe occlusion guard: tracks core gameplay HUD screens (`+0x84c0b710`, `+0x84c08300`, `+0x84c0afe0`) via `hos_game_hud_gone()`. In `occ_collect()`, whenever `hos_game_menu_open()`, `hos_game_hud_gone()`, `wheel_drawn_at` recent (<= 30 presents), or `world_drawn_at` stale (> 2 presents) — plus a 1,500 ms exit grace hold-off — **never write `0`** into occlusion query slots (leaves world objects visible). Covers Start/Items/Settings/Options, L1/R1 Quick Switch, flute, and flute Song Menu so exiting never triggers a 2–3 s world reload. | Default ON when `RX_VK_OCC_QUERIES=1`; `RX_VK_OCC_MENU_GUARD=0` off; `RX_VK_OCC_MENU_HOLD_MS=1500` |
| **FB2** | `gpu/vk/vk_draw.cpp` | Mesh-fallback hot-path overhaul in `fallback_record()` & `draw()`: (1) single `vkCmdUpdateBuffer` for the 32-byte header instead of 4 `vkCmdFillBuffer` dispatches; (2) targeted `VkMemoryBarrier2` stage/access barriers (`TRANSFER`/`COMPUTE`/`DRAW_INDIRECT`/`VERTEX_SHADER`) instead of 4–5 nuclear `full_barrier(cmd)` calls that flush CB/DB caches; (3) cached `input.address` instead of `vkGetBufferDeviceAddress`; (4) skip redundant `bind_descriptors(COMPUTE)` and `bind_descriptors(GRAPHICS)` on `fallback_sub > 0` in `fallback_multi` loops. | Default ON; `RX_VK_FB_OPT=0` reverts |
| **BDA1** | `gpu/vk/vk_memory.cpp`, `gpu/vk/vk_temporal.cpp`, `gpu/vk/vk_draw.cpp` | Cache `Pool::mirror_address` on `Pool` and populate `BufferRef::address` from `Pool::address`/`Pool::mirror_address` in `gpu_buffer_bind()`. `vk_temporal.cpp::device_address()` and `fallback_record()` read `r.address` directly, eliminating ~150–300 `vkGetBufferDeviceAddress` calls/frame. | Always on (pure cache) |
| **BI1** | `gpu/vk/vk_replay.cpp` | `RX_VK_BATCH_IDLE_MIN=<n>`: minimum held command buffers before `batch_gpu_idle()` flushes. Targets the ~7 flushes/frame (1.5 CBs/flush) and 3.7–5.0 ms `QSub`/`agc_ms` overhead on PS5_Mesa. | Default `1` (unchanged); test `4` or `6` (or `RX_VK_BATCH_IDLE=0`) |
| **RC1** | `gpu/vk/vk_recorder.h` | Honor `RX_VK_RECORDER_SPIN_US` in `parts` mode (`g_spin_ns ? g_spin_ns : parts ? kPartsSpin : ...`) so the recorder thread stops sleeping ~886 times/sec (~207 sleeps/sec < 200 us). | Opt-in via `RX_VK_RECORDER_SPIN_US=200` |

### Backup manifest (`Z:\GAMEremake\_port1125b\before_p1\`)
`game_menu.c`, `vk_draw.cpp`, `vk_memory.cpp`, `vk_recorder.h`, `vk_replay.cpp`, `vk_temporal.cpp`.

---

## 3. Switch Matrix: Universal vs Mode-Specific

All Phase 1 code lives cleanly in one build. Only a small set of env switches differ between modes:

### Universal (keep in ALL modes)
```ini
RX_VK_MIHAWKGEN=0
RX_VK_OCC_QUERIES=1
RX_VK_OCC_FALLBACK=0
RX_VK_OCC_MENU_GUARD=1
RX_VK_FB_OPT=1
RX_VK_DS_LAYOUTS=1
RX_VK_TARGET_POOL_HOLD=1
HOS_OCB_PRELOAD=0
HOS_RADV_WAIT_SLEEP_US=100
RX_VK_SHADOW_MAP_SIZE=50
RX_VK_FSR_LOD=1
RX_VK_DLSS_LOD_OFFSET=-1.2
RX_VK_ZONE_LOAD=1
RX_VK_RESTORE_ROOM_MB=832
RX_VK_RESTORE_N=4
RX_VK_TEX_FIRST_SMALL_CAP=512
RX_VK_TEX_FIRST_SMALL_BACK_MB=32
RX_VK_UPLOAD_BUDGET_MS=24
RX_VK_REMADE_BUDGET_MS=8
# Tuning levers to A/B in Phase 2:
RX_VK_BATCH_IDLE_MIN=4
RX_VK_RECORDER_SPIN_US=200
RX_VK_RECORDER_PIN=ff
# Remove RX_VK_TASK_NOOCCL if currently set (test safety under nongg)
```

### Mode-specific switches
| Setting | Mode 1: Unlocked 60 Test | Mode 2: 30→60 FG (FSR 3.1 FI, Phase 3) | Mode 3: Smoothed 30 (Phase 4) |
|---|---|---|---|
| `HOS_PERF_30` | `0` | `1` | `1` |
| `HOS_FPS_MAX` | `60` | `30` | `30` |
| `HOS_MENU_60` | `0` (already 60) | `1` | `1` |
| `RX_VK_FRAMEGEN` | `0` | `1` | `0` |
| `RX_VK_FSR_FG` | `0` | `1` (once Phase 3 wired) | `0` |
| `RX_VK_FG_HUD` / `CHAINMV` / `SNAP` | `0` | `1` (keep `RX_VK_FG_LOWLAT` OFF) | `0` |
| `RX_VK_ASYNC` + `RX_VK_CAPTURE` | **Test `1` in Run B** (with CG1 guard) | `0` (cleaner FIFO pacing) | `0` (lowest latency) |

---

## 4. Phase 2 Test Plan (Unlocked 60 FPS Gate)

Rebuild title (no shader script needed) and run two short unlocked tests over the heavy route (**the town Market, the first forest, the village, the open field** — plus open/close Pause/Items/Settings, L1/R1 Quick Switch, flute, and flute Song Menu for 3–5 s each to verify **OCM1** leaves the world intact):

- **Run A (Sync unlocked + Phase 1):** Universal block above + `HOS_PERF_30=0 HOS_FPS_MAX=60 RX_VK_FRAMEGEN=0 RX_VK_OCC_LOG=1`.
  - Check log for `(OCM1)`, `(FB2)`, `(BI1)`, `occlusion queries:` % zero, `batched submits:` flushes/120 presents, `QSub`, `GPU time`, and FPS vs draws against `49.log`.
  - Optional quick A/B: `RX_VK_RECORDER=off` vs `=thread` (`RX_VK_RECORDER_PIN=ff RX_VK_RECORDER_SPIN_US=200`), and `RX_VK_PIPE_AREAS=6` if re-entry `programs` spikes appear.
- **Run B (Render-thread unlocked, if Run A is close):** Add `RX_VK_ASYNC=1 RX_VK_CAPTURE=1` (CG1 memory guard active; check free memory & any 1-frame glitches).

**Decision gate:**
- **>= 55 FPS minimum** in heavy areas without hitches → continue pushing native unlocked 60 (e.g., `FallbackBuffers` ring batching, fresh PGO + RADV PGO, far-cascade shadow BYML tuning).
- **< 55 FPS minimum** in Market/first forest → move straight to **Phase 3 (HUD-less AMD FSR 3.1 FI in `vk_fsr3fi.cpp` + `dlss_actor` fix)**, keeping **Phase 4 (Smoothed 30 + shutter motion blur)** as the zero-artifact baseline mode.

---

## 5. Findings on Frame Generation & `SavageWindRecomp` (Reference)

- **Why custom `fg_synth3.comp` failed:** (1) `RX_VK_FG_LOWLAT=1` broke FIFO refresh cadence (proven §55); (2) `dlss_actor.vert`/`.frag` drops multi-bone limbs/hair at `TOL=64`, and `s.actor` pipeline has `VK_CULL_MODE_NONE` with no depth test so loose TOL overwrites frontfaces with backfaces; (3) per-pixel heuristic switching produces confetti/speckle whenever colors are dark (§56) or disoccluded.
- **Why Phase 3 uses `vk_fsr3fi.cpp`:** All 17 official AMD FidelityFX FSR 3.1 FI + Optical Flow v5 shaders are already compiled in `vk_fsr3fi.cpp`. It was disabled upstream solely because HUD-less capture (`HUD1`) did not exist on Nov 10. Feeding `hud.scenes[cur]` into `fsr3fi::generate()` + running our existing `FL1`/`HB2`/`HC1`/`CG4` composite/gate over its output (~85 MB VRAM, guarded by `fv_room()`) replaces the heuristic synth with AMD's 7-level OF v5 + 13-mip SPD vector/color inpainting pyramids.
- **Extrapolated from `SavageWindRecomp` (BotW PS5):** `SAVAGEWIND_CORES=0` matches our `HOS_VCORES=0`; dedicated render thread maps to our `RX_VK_ASYNC=1 + RX_VK_CAPTURE=1` (CG1-guarded); keeping pipelines longer across areas (`RX_VK_PIPE_AREAS`) reduces re-entry stalls; BYML shadow/cascade distance tuning scales directly with draw count.


---

## 7. Console Test Results — Phase 1 & Phase 2 Unlocked Gate (`54.log`, `55.log`, `56.log`)

All three runs used the Phase 1 build (`OCM1`, `FB2`, `BDA1`, `BI1`, `RC1`) at docked `1920x1080`, `HOS_RES_SCALE=0.9` (`1746x982 -> 1920x1080` FSR 3.1), `RX_VK_SHADOW_MAP_SIZE=50`, unlocked (`HOS_PERF_30=0`, `HOS_FPS_MAX=60`), matching `49.log`'s resolution and shadow settings.

### Draw-Bucket Comparison (`49.log` baseline vs `55.log` vs `56.log`)

| Draw bucket | `49.log` (baseline, OCC=0) | `55.log` (P1, OCC=1 + OCC_COPY=1) | `56.log` (P1, OCC=0) |
|---|---:|---:|---:|
| `1000–1500` | `53.0 fps` / `12.0 ms` GPU / `494` bar | `48.0 fps` / `10.3 ms` GPU / `406` bar | `60.6 fps` / `9.0 ms` GPU / `378` bar |
| `1500–2000` | `47.3 fps` / `14.5 ms` GPU / `589` bar | `42.2 fps` / `15.0 ms` GPU / `445` bar | `44.0 fps` / `14.5 ms` GPU / `430` bar |
| `2000–2500` | `40.3 fps` / `16.9 ms` GPU / `670` bar | `37.0 fps` / `15.0 ms` GPU / `469` bar | `36.8 fps` / `16.2 ms` GPU / `480` bar |
| `2500–4500` | `33.7 fps` / `19.8 ms` GPU / `747` bar | `29.5 fps` / `15.8 ms` GPU / `483` bar | `31.4 fps` / `16.4 ms` GPU / `486` bar |

### Key Findings

1. **`FB2` delivered a major GPU win (-3.4 to -4.3 ms GPU time, -35% to -42% full barriers):**
   - At 2,500–4,500 draws, full GPU barriers dropped from **`747` → `483–486`**, and heavy GPU time dropped from **`19.8–20.0 ms` → `15.7–16.4 ms`** (longest submission nearly halved from `8.1 ms` → `4.3–5.4 ms`).
   - This gives **~10–15 ms of GPU headroom** at 30 FPS base — critical for Phase 3 AMD FSR 3.1 FI.
2. **`54.log` regression root cause confirmed and solved (`RX_VK_OCC_COPY=1`):**
   - Without `RX_VK_OCC_COPY=1`, `occ_collect()` called `vkGetQueryPoolResults` ~120 times per ~7–10 frames at **`553–651 µs` each** (~10+ ms/frame CPU regression, spiking Presentation Thread kernel time to `26%`).
   - Adding `RX_VK_OCC_COPY=1` in `55.log` confirmed PS5 allocates the 1 MB coherent host buffer cleanly and dropped `occ_collect()` from **`626 µs` → `18.5 µs`** (**34× faster**), dropping kernel CPU back to `8–9%`.
3. **Occlusion queries A/B (`55.log` vs `56.log`):**
   - **The open field:** `55.log` (`OCC=1` + `OCC_COPY=1`) held **`36.9–42.1 fps`** with zero `<30` dips and eliminated `56.log`'s `22.7–23.4 ms` GPU spikes (`14.4–17.9 ms` max).
   - **The town Market:** `56.log` (`OCC=0`) ran **`32.4–38.4 fps`** vs `55.log`'s **`29.7–33.3 fps`** (+4–5 fps faster). Market issues ~800 queries/frame, costing **+4–5 ms/frame** of Presentation Thread CPU (`24.2–24.9 ms/present` vs `18.5–20.8 ms/present`) for ~0 ms GPU gain because Market is CPU-bound.
   - **Recommendation:** Keep `RX_VK_OCC_QUERIES=0` for Market-heavy / general play (unless we later optimize per-draw query recording overhead). `OCM1` remains compiled in and active whenever `RX_VK_OCC_QUERIES=1` is used.
4. **`BI1` (`RX_VK_BATCH_IDLE_MIN=4`) caused a 10× readback latency regression — revert to default `1`:**
   - In `49.log` (default `1`), `readbacks of GPU results` waited **`0.01–0.02 ms` each** (`batched submits: poll 0`).
   - In `55.log` and `56.log` (`RX_VK_BATCH_IDLE_MIN=4`), readbacks waited **`0.12–0.20 ms` each** (`batched submits: poll 27–33`) because holding CBs delayed GPU write-backs needed by `MainThread`/`ModuleSystemWorker` — costing ~1–2 ms/frame. Remove `RX_VK_BATCH_IDLE_MIN=4` (or set `=1`).
5. **`RC1` (`RX_VK_RECORDER_SPIN_US=50`):**
   - Clean sweet spot: `spun idle` dropped from `1.54 s` (`200 µs`) to `0.48 s` (`50 µs`) while cutting short sleeps vs `49.log`.
6. **Phase 2 Unlocked 60 FPS Gate Verdict — NO-GO for locked 55–60 FPS; PROCEED TO PHASE 3 (AMD FSR 3.1 FI):**
   - Even with `FB2` bringing Market GPU time under 16.67 ms (`14.4–16.7 ms`), Presentation Thread CPU replay is **`18.5–23.1 ms/present`** (total frame `26–31 ms` = **`32–38 fps`** in Market, **`32–45 fps`** in Field; Field also hits `22–23 ms` GPU peaks with `OCC=0`).
   - Adding `RX_VK_ASYNC=1 + RX_VK_CAPTURE=1` (with `BI1=1`) could lift unlocked to ~40–48 fps, still well below the **55 FPS minimum** gate.
   - Therefore: **move to Phase 3 — wire HUD-less AMD FidelityFX FSR 3.1 Frame Interpolation (`vk_fsr3fi.cpp`) over a rock-solid 30 FPS base (`HOS_PERF_30=1`)**, leveraging Phase 1's `FB2` GPU headroom so 30 base never drops!


---

## 8. Option B (`57.log`) & Phase 3 Implementation — HUD-less AMD FSR 3.1 Frame Interpolation (`FSR3_HUD1`, `FSR3_MEM1`, `FSR3_CUT1`)

### Option B (`57.log` — `RX_VK_ASYNC=1` + `RX_VK_CAPTURE=1` + `RX_VK_BATCH_IDLE_MIN=1`)
- Confirmed regression on this port:
  - `1000–1500` draws: `41.7 fps` (vs `60.6` in `56.log`), `2000–2500`: `34.0 fps` (vs `36.8`), `2500–4500`: `30.5 fps` (vs `31.4`).
  - Root cause: `RX_VK_ASYNC=1` disables `RX_VK_READBACK_EARLY`, causing `readbacks of GPU results` wait time to jump to **`1.92 ms` each** (~100× worse than `49.log`'s `0.01–0.02 ms`), while `CG1` clamped captures to `128 MB` at `1020 MB` free memory.
  - **Decision:** Keep `RX_VK_ASYNC=0`, `RX_VK_CAPTURE=0`, `RX_VK_OCC_QUERIES=0`, `RX_VK_BATCH_IDLE_MIN=1` (NOT `4`, which caused 10× readback waits in `55`/`56.log`).

### Phase 3 Code Changes (`FSR3_HUD1` + `FSR3_MEM1` + `FSR3_CUT1`)
- **Backups:** `Z:\GAMEremake\_port1125b\before_p3\` (`vk_fsr3fi.h`, `vk_fsr3fi.cpp`, `vk_framegen.cpp`).
- **Stamped files untouched:** shader stamp verified **`2ad58d0865030a27`** (no shader rebuild).
- **PS5 Clang compile check (`check.py`):** `vk_fsr3fi.cpp`, `vk_framegen.cpp`, `vk_fsr3_inputs.cpp`, `vk_temporal.cpp` all **`rc 0`**.

#### What changed:
1. **`FSR3_MEM1` (`gpu/vk/vk_fsr3fi.h`, `gpu/vk/vk_fsr3fi.cpp`):**
   - Added `Inputs::allow_alloc` and `fsr3fi::ready()`.
   - Before allocating ~87 MB of FSR 3.1 FI internal images (`prepare()`), checks `allow_alloc` (set to `fv_room(128ull << 20)` on PS5 — requires 128 MB free above `HOS_PS5_TEX_RESERVE_MB` + evict band). If short, defers cleanly without setting `g.failed = true`.
2. **`FSR3_HUD1` (`gpu/vk/vk_framegen.cpp::fsr3fi_frame()`):**
   - Previously fed `fg.frames[cur]` (HUD baked in!) into AMD FSR 3.1 FI, causing HUD smearing / ghost trails / transparent boxes, which is why `RX_VK_FSR_FG` was disabled on 2026-11-10 before `HUD1`/`HB2`/`HC1`/`FL1` existed.
   - Now feeds **HUD-less `hud.scenes[cur]`** (`RX_VK_FG_HUD=1`) into AMD's 17-pass FSR 3.1 FI (which automatically receives reversed depth + camera + `dlss_actor` skinned actor motion vectors via `vk_temporal.cpp:1416` → `fsr3_inputs::take_motion()`).
   - Forces `in.reset = true` whenever `use_hudless` transitions (so FSR 3.1 FI never blends a HUD-less frame with a HUD-included frame).
   - After copying `fsr3fi::made_image()` into `set.frame[0]`, runs **`fade_fit` (`FL1`) + `hb_run` (`HB2`) + `hud.over_pipe_rgba8` (`HC1`)** at `t = 0.5f` so native-1080p HUD, smoothly moving speech bubbles, and screen fades composite cleanly on top of AMD's interpolated 3D scene.
3. **`FSR3_CUT1` (`gpu/vk/vk_framegen.cpp::fsr3fi_frame()`):**
   - Tracks `pyr_camera(pyr.cam)` for hard camera cuts (`>35%` screen jump) and checks `hos_game_menu_open()` + menu-opening hold (`CUT1`/`MN2`/`MN4`).
   - While a pause/panel menu is open or opening, calls `fsr3fi::reset()` and copies `fg.frames[prev]` cleanly (skipping all 17 FSR 3.1 compute passes and preventing any 2D UI warping).
   - On any cut/reset/first frame where `fsr3fi::generate()` returns `false` while `fsr3fi::ready()` is true, outputs a clean copy of `fg.frames[prev]` instead of falling through to blurry `make_flow + synth_pass` across a cut!

### Phase 3 Console Test Env (`longshot_env.txt`)
- Locked 30 FPS base (`HOS_PERF_30=1`, `HOS_FPS_MAX=60`, `HOS_MENU_60=1`), `RX_VK_FRAMEGEN=1`, `RX_VK_FSR_FG=1`, `RX_VK_FG_HUD=1`, `RX_VK_FG_SNAP=1`, `RX_VK_FG_LOWLAT=0` (critical — LL1 off!), `RX_VK_MIHAWKGEN=0`, `RX_VK_OCC_QUERIES=0`, `RX_VK_BATCH_IDLE_MIN=1`, `RX_VK_FB_OPT=1`, `RX_VK_RECORDER_SPIN_US=50`, `RX_VK_ASYNC=0`, `RX_VK_CAPTURE=0`.


---

## 9. Phase 3 First Console Test (`58.log` + Video) & `FSR3_PERF1` Polish

### What Worked in `58.log`
- **600/600 gameplay frames** made by **AMD FSR 3.1 FI** in **HUD-less + HB2/FL1** mode (`FSR3_HUD1`), `0` memory issues (`999–1,355 MiB` free direct RAM), `actor motion` active (~55–85 draws/frame), `take_motion` active.
- Video (`2026-12-02_03-30-47.mp4`) confirmed night grass, mountains, sky, trees, the hero's torso/shield/scabbard/cap, and HUD are dramatically cleaner than custom `fg_synth3.comp` (zero garbling or block dragging).

### Root Causes of the Two Caveats
1. **Performance hit & stutter:**
   - **Env override bug:** `HOS_FPS_MAX=60` in `longshot_env.txt` overrode `HOS_PERF_30=1` (`hos_main.c:2418` uses `setenv(..., 0)` — `58.log` literally printed `perf30: the game held to 60 fps`!). So the game ran unlocked at `35–46 fps` base → `70–92 fps` output into a 60 Hz display (`PT1` toggled on/off 25 times, `57–93` late `17–25 ms` frames per 5 s, `39.8 ms` latency). **Fix:** remove `HOS_FPS_MAX=60` (or set `HOS_FPS_MAX=30`).
   - **GPU overhead (`16.2 ms -> 21.5 ms` at 2,000–2,500 draws):** `vk_framegen.cpp::pass()` emitted ~27 `full_barrier(cmd)` full RDNA2 pipeline flushes per frame (22 inside `hb_run()` alone) + ran 3 wasted `fg.luma`/`pyr_down` passes unused by FSR 3.1 FI.
   - **Code fix (`FSR3_PERF1` in `vk_framegen.cpp`):** Replaced `full_barrier(cmd)` inside `pass()` with targeted `COMPUTE -> COMPUTE|TRANSFER` `VkMemoryBarrier2` (`RX_VK_FG_FAST_BARRIER=0` reverts), and deferred `fg.luma` + `pyr_down` lazily to fallback frames only. PS5 Clang `check.py` `rc 0`, shader stamp unchanged `2ad58d0865030a27`.
2. **Ghosting on the hero's face/hair/arms/legs (`jump_03.png`) & the guide (`navi_02.png`):**
   - **The hero's limbs/face/hair:** Frame-by-frame 1080p inspection (`jump_02.png` vs `jump_03.png`) shows the hero is interpolated to the exact midpoint, with thin dark silhouette contours floating off grazing-angle edges (forearm, fist, front boot, face/hair). Cause: `dlss_actor.frag` uses `tolerance = 64` ULPs (`~0.2 mm` at the hero's distance!), discarding grazing/blendshaped silhouette pixels so foreground depth gets paired with the background's camera MV. **Test fix:** `RX_VK_DLSS_ACTOR_TOL=512` (or `1024`, ~1.5–3 mm — still far tighter than any background separation).
   - **The guide during fast 80 px/frame night camera spins (`navi_02.png`):** White guide is tracked accurately at center by AMD Optical Flow, while twin dark guide-wing silhouettes appear at `±40 px` (half the sky's camera-spin vector) because the guide's translucent glow does not write depth (`scene_depth` = sky), so FSR 3.1 FI's depth-based disocclusion mask sees no foreground discontinuity at the guide's edges.


---

## 10. Root-Cause Proof & Fix for the hero's Missing-Texture / Garbling Holes (`59.log`, `60.log`, `61.log`, `ACT1`)

### Console Proof (`59.log`, `60.log`, `a.mp4` vs `b.mp4`)
- **Pacing locked after removing `HOS_FPS_MAX=60` + `FSR3_PERF1`:** `59.log` & `60.log` achieved **`300/300` on time, `0` late, `298–299/300` (99.3–99.7%) at locked `16.67 ms`** (GPU `19.0–20.5 ms`, GPU wait dropped `7.0 ms -> 0.4–1.8 ms`).
- **A/B video proof (`a.mp4` vs `b.mp4`):**
  - `a.mp4` (`RX_VK_DLSS_ACTORS=0`): **Eliminated** all sky-colored inpainting holes / "missing textures" on the hero's hair, forehead, cheek, elbow, and boots, but caused whole-hero ghosting during fast 360° camera spins (camera MV only).
  - `b.mp4` (`RX_VK_DLSS_ACTORS=1` + `RX_VK_DLSS_ACTOR_LIVE=1`): Kept the hero's cap, ear, torso, shield, and gauntlet razor-sharp during fast spins, but **ripped sky-colored `P_FI_INPAINTING` holes right along the hero's hairline, forehead, cheek, elbow, and front boot** (`vidb/crop_01..04.png`). `LIVE=1` still reproduced it (ruling out stale CPU `ub_read`), and `TOL=1024` made it worse (confirming a MV seam discontinuity between sub-meshes of the hero).

### Smoking Gun in `61.log` (`RX_VK_DLSS_TRACE=600`, frame `2700`, 1,866 draws)
1. **The hero's largest sub-mesh (`ib=fd7701700`, `47,991` indices = 15,997 triangles — more than all of the hero's other 13 sub-meshes combined: hair, face, arms, boots!) was SILENTLY REJECTED by `skin_check()`:**
   - Draws `#2` (`prog e56b2a466be24f0f`, prepass) and `#948` (`prog 22412f4b555c8582`, main pass) bind the global `16960`-byte scene UBO at **`u3=53a2bd300/16960`** (`16960 % 48 = 16 != 0`) and shift the hero's exact `281`-bone palette to **`u4=44cef0a00/13488`** (NVN cbuf 7)!
   - Sixteen additional 4-bone skinned draws (`#180..182, #537, #1441..1444, #1453..1456, #1479..1482`, `u4=44cfb1900/192` etc.) also shift their bone palette from `u3` to `u4` for the same reason.
   - Because `vk_draw.cpp::skin_check()` only checked `s.ubo[0][3]`, it dropped all 18 draws. The hero's cap/ear/torso/shield received accurate `0 px` actor MVs while his adjacent 47,991-index hair/face/arms/boots kept the background's `+60 px` camera MV, causing AMD FSR 3.1 FI's disocclusion detector to rip the hero's hair/face off his cap and fill the gap with sky inpainting!
2. **281-bone palette vs 280-bone cap (`vk_temporal.cpp:1066`):**
   - The grown hero's bone palette `44cef0a00` is `13488` bytes = **`281` bones**, and three of the hero's sub-meshes (`7a8f0941`, `2e3752b6`, `2fd8c7ca`) use `R16UI` joint indices (`> 255`). `vk_temporal.cpp:1066` clamped `nbones` to `280`, silently dropping bone index `280` in `dlss_actor.vert:41`.

### Fix Implemented (`ACT1` — Backups in `_port1125b/before_p3b/`)
- **`gpu/vk/vk_draw.cpp` (`skin_check` & `character_draw`):** Added `is_bone_palette(u)` helper; when `s.ubo[0][3]` is not a bone palette (`size < 48 || size % 48 != 0`), falls back to `s.ubo[0][4]` (`RX_VK_DLSS_ACTOR_U4=0` reverts for A/B; `character_draw` also requires `va6` joint attribute non-zero so stale `u4` on static draws never matches).
- **`gpu/vk/vk_temporal.cpp` (`temporal_note_skinned_draw`):** Raised `nbones` clamp from `280` to `512` (covers the hero's 281-bone palette cleanly with zero shader rebuild).
- **Verified:** PS5 Clang `check.py` `rc 0` on both TUs; `translator_files.stamp` unchanged (`2ad58d0865030a27`).


---

## 11. Overnight FG Performance Optimization (`ACT2`, `FSR3_INP1`, `FSR3_PERF2`) & Env/Code Audit

### Causes of Framerate Drops with AMD FSR 3.1 FI (`59.log` / `60.log`)
1. **Heavy 2,800–3,643-draw scenes (`59.log` `f3360`/`f7200`/`f7320`: `26.4–28.5 fps`):**
   - Replay CPU `submit` hit `27.6–30.4 ms` (`draw 14.5–19.2 ms` + `slot wait 5.3–8.3 ms`), and replay `GPU time` hit `22.4–23.3 ms` + separate FG/HB2 overhead pushed total GPU time over the `33.3 ms` 30-FPS frame budget.
   - Four major FG-specific overheads were identified inside that budget:
     - **2× duplicate actor motion draws (`ACT2`):** the game draws every skinned actor twice per frame into `1746×982 c[122] d126` (prepass + main pass with identical geometry/origin/bones, different `program`), wasting **50.5–50.8%** of `actor_motion` CPU (`ub_read`/staging) and GPU skinning (`91k–115k` duplicate skinned triangles/frame in `61.log`/`62.log`).
     - **Duplicate `fsr3_prep.comp` + `take_motion` copy + 27.5 MB VRAM (`FSR3_INP1`):** Because `fsr3_upscale()` ran `fsr3_inputs::prepare()` right before `temporal_upscale()`, every frame allocated 27.5 MB of duplicate `1746×982` images (including an unused 13.7 MB `s.color`), ran `fsr3_prep.comp` + 2 `full_barrier`s, then overwrote `s.motion` with `take_motion()` + 2 more barriers — even though `temporal_upscale()` already computes bit-for-bit identical reversed `s.depth` and actor-tracked `s.motion` at exact `(rw, rh)`!
     - **Serial Optical Flow + Game-MV barriers & 102 heap allocs/frame (`FSR3_PERF2`):** `vk_fsr3fi.cpp` allocated 3 `std::vector`s per pass × 34 dispatches/frame and serialized 6 heavy FI passes after 20 tiny OF pyramid barriers (leaving 35 of 36 RDNA2 CUs idle on `l=6..5`), plus emitted back-to-back `COMPUTE` + `ALL_COMMANDS` + `full_barrier` drains at the end of `fsr3fi_frame()`.
     - **`hb_run()` (`RX_VK_FG_HUDTRACK=1`):** Runs 22 compute dispatches + 22 barriers every frame — including `step(5)` at `1675 × 2047` = **53,760 workgroups (`3.44 M` threads)** — purely to interpolate floating NPC speech bubbles. (`RX_VK_FG_HUDTRACK=0` skips 20 dispatches & `step(5)` while keeping crisp 1080p static HUD + `FL1` fades.)
2. **Area-entry / turn texture upload spikes (`59.log` `f3240`, `60.log` `f2640`/`f2880`: `23.7–27.3 fps`):**
   - `slow submit: 44–115 ms` dominated by `uploads 20–74 ms` (`RX_VK_UPLOAD_BUDGET_MS=24` + `CD1` immediate character uploads) and `slot wait 29–205 ms`. Not FG-specific.

### FG Optimizations Applied to Dev Tree (Backups in `_port1125b/before_p3c/`)
1. **`ACT2` ([vk_temporal.cpp](../../gpu/vk/vk_temporal.cpp)):**
   - Deduplicates same-frame multi-pass actor redraws (matching `frame, depth, vbuf, ibuf, count, base_vertex, object, bones`, different `program`) before `ub_read()`, and omits `program` from `dlss_actor::key()` when enabled (`RX_VK_DLSS_ACTOR_DEDUP=0` reverts). Cuts actor draws & skinned triangles in half (~50.5–50.8%).
   - Replaces `full_barrier(cmd)` after pose `vkCmdCopyBuffer` in `actor_motion()` with a targeted `TRANSFER_WRITE -> VERTEX_SHADER|COLOR_ATTACHMENT` `VkMemoryBarrier2`.
2. **`FSR3_INP1` ([vk_fsr3_inputs.h](../../gpu/vk/vk_fsr3_inputs.h), [vk_fsr3_inputs.cpp](../../gpu/vk/vk_fsr3_inputs.cpp), [vk_fsr3.cpp](../../gpu/vk/vk_fsr3.cpp), [vk_temporal.cpp](../../gpu/vk/vk_temporal.cpp)):**
   - Shares `temporal_upscale`'s reversed `s.depth` and actor-tracked `s.motion` directly with `fsr3_inputs` via `publish_temporal()` when FSR 3.1 runs on the temporal chain (`RX_VK_FSR3_SHARE_INPUTS=0` reverts). Saves **27.5 MB VRAM**, 1 full `1746×982` compute dispatch, 1 full `1746×982` image copy, and 4 GPU barriers per frame.
3. **`FSR3_PERF2` ([vk_fsr3fi.cpp](../../gpu/vk/vk_fsr3fi.cpp), [vk_framegen.cpp](../../gpu/vk/vk_framegen.cpp)):**
   - Replaced 3 `std::vector` heap allocs/pass in `record_pass()` with fixed `[20]` stack arrays (-102 heap allocs/frame).
   - Wave-overlapped 6 independent FI passes (`RECONSTRUCT_AND_DILATE`, `RECONSTRUCT_PREVIOUS_DEPTH`, `SETUP`, `GAME_MOTION_VECTOR_FIELD`, `GAME_VECTOR_FIELD_PYRAMID`, `DISOCCLUSION_MASK`) with early OF passes (`PREPARE_LUMA`, `LUMINANCE_PYRAMID`, `l=6`, `l=5`), removing 6 compute barriers (`RX_VK_FSR3_WAVE_OVERLAP=0` reverts).
   - Collapsed redundant end-of-`fsr3fi` barriers (`P_FI_INPAINTING` barrier suppressed, `ALL_COMMANDS -> COMPUTE|TRANSFER`, `vk_framegen.cpp:2647` `full_barrier -> TRANSFER->COMPUTE`).
- **Verified:** All 5 modified `.cpp` files passed PS5 Clang `check.py` (`rc 0`), `translator_files.stamp` unchanged (`2ad58d0865030a27`).


---

## 12. Root Cause & Universal Fix for Missing Actor Limbs / Ghosting (`ACT3` + `ACT4` — VERIFIED ON PS5 IN `71.log`)

### Root Cause (`64.log` / `65.log` / `70.log` / `71.log`)
- Motion-vector visualization (`RX_VK_DLSS_DEBUG=motion` + `RX_VK_DLSS_ACTOR_TOL=1000000000`) proved the hero's collar, earring, sleeves/arms, hands, tights/legs, and boots below cuffs received **zero** fragments from `actor_motion()` even with fragment depth discard completely disabled.
- One-shot CPU-skinning X-ray (`RX_VK_DLSS_ACTOR_DIAG=1` in `70.log` the young hero & `71.log` the grown hero) caught the exact cause across **100%** of broken meshes on the grown hero (8 draws = 39,993 indices), the young hero (7 draws = 23,529 indices), and NPCs/birds/horses (`6cdcf3cf`, `2d8d4df6`, `105740e6`, `5be95e36`, `11ececb5`, `2efa53ab`, `a6d37b70`):
  - Because GPUs lack a 3-byte `RGB8` vertex attribute format, the game's **3-bone** and **7-bone** (`4 + 3`) skinned meshes pack their last 3 weights into `RGBA8` with the unused 4th channel padded to `0xFF` (`255` = `1.00`), e.g. `v0_w = (255, 0, 0, 255)` or `(0, 0, 0, 255)` with `w3ff = 100%`, `avg_all = 510.0`, `avg_no3 = 255.0`.
  - `dlss_actor.vert` summed all 4 components, yielding `wsum = 2.00` instead of `1.00`, which doubled the bone translation and launched every 3-bone and 7-bone mesh ~10 m off the top of the screen (`ndcY = -2.99 .. -2.17`, `vis = 0/32`).

### Fixes Applied to Dev Tree (Backups in `_port1125b/before_p3d/` & `_port1125b/before_p3e/`)
1. **`ACT3` ([vk_temporal.cpp](../../gpu/vk/vk_temporal.cpp), [vk_draw.cpp](../../gpu/vk/vk_draw.cpp)):**
   - `bones_used()` skips primitive-restart indices (`0xFF`/`0xFFFF`/`0xFFFFFFFF`); `temporal_note_skinned_draw()` never permanently caches `0` in `s.model_bones` and falls back to `min(bones_size/48, 512)` on failure (`RX_VK_DLSS_ACTOR_BONES_FALLBACK=0` reverts).
   - Added gated one-shot `RX_VK_DLSS_ACTOR_DIAG=1` logger (off by default, zero runtime cost when unset).
2. **`ACT4` ([dlss_actor.h](../../gpu/vk/dlss_actor.h), [dlss_actor.vert](../../gpu/vk/shaders/dlss_actor.vert), [dlss_actor_vert_spv.h](../../gpu/vk/shaders/dlss_actor_vert_spv.h), [vk_temporal.cpp](../../gpu/vk/vk_temporal.cpp)):**
   - Added `dlss_actor::kTriple` (bit `512 << set`, 3 influences) and `dlss_actor::kNormWeight` (bit `2048`, fallback weight normalization) to `dlss_actor.vert` and recompiled `dlss_actor_vert_spv.h` (`SPIR-V 1.6`, `vulkan1.3`).
   - `bones_used()` automatically inspects each model's last `RGBA8` weight set once on first sight, detects trailing `0xFF` padding (`w3 == 255` on ≥ 98% of non-zero vertices with `avg_all >= 480` and `avg_no3 ∈ [240..270]`), caches `extra_fmt` (`kTriple << last` / `kPair << last` / `kNormWeight`) alongside `nbones`, and ignores the padded joint in `nbones` (`RX_VK_DLSS_ACTOR_PAD_FIX=0` reverts).
- **Verified on Base PS5 (`71.log`, 2026-12-02):**
  - 24/24 logged padded models matched `avg_all = 510.0`, `avg_no3 = 255.0`, `w3ff = 100.0%` (`kTriple` `0x200`/`0x400`).
  - **36/36** gameplay draws on frame `f3125`: **0** with `ws != 1.00`, **0** with `vis == 0`.
  - User visual confirmation: *"holy fuck its perfect now i cant believe my eyes"*.
  - Pacing: `302/302` and `300/300` frames shown on time (`0` late, `12–17 ms` cadence, `0` sets cut short), `600/600` HUD-less FSR 3.1 FI frames, VRAM `2.0–2.3 of 2.5 GB`, `actor motion 0.61–1.18 ms CPU`.


---

## 13. Heavy-Scene FSR 3.1 FG Optimizations (`FSR3_PERF3`, `FSR3_PERF4`, `ACT5`)

### Root Causes in Heavy Scenes (`73.log`, `flashing_boss.log`, `59.log`–`62.log`)
- `73.log` (`1,855 draws`, `20.0 ms` replay GPU time + `15.9 ms` CPU replay, `29.2 fps` with `10` frames `> 40 ms` and `9` FG copies `> 17 ms`) showed heavy scenes leaving only ~11 ms of GPU headroom and ~14 ms of CPU headroom for the entire FSR 3.1 FI + HUD + actor-motion pipeline:
  1. **Redundant 1080p full-frame copies & extra VRAM in `fsr3fi`:** `fsr3fi::run()` copied `color -> fi_previous_source` (8.3 MB/frame) and `made[0] -> set.frame[0]` (8.3 MB/frame) with 3 full-queue barriers (`COMPUTE <-> TRANSFER`), plus allocated two 8.3 MB intermediate images (`16.6 MB` VRAM) and ran `fade_fit()` serially after `P_FI_INPAINTING`.
  2. **23-dispatch / 53,760-WG speech-bubble tracker (`hb_run()`) running unconditionally under FSR 3.1 FI:** Every interpolated frame ran `fg_hud_track.comp` (`3.55 M` GPU threads + 23 barriers, including `step(5)` at `1675 × 2047`) solely to warp floating NPC speech bubbles; even `RX_VK_FG_HUDTRACK=0` still ran `step(0) + step(1)` (`4.1 M` texture fetches/frame).
  3. **`actor_motion()` CPU & GPU overhead (`vk_temporal.cpp`):** Up to `2.324 ms/frame` CPU from ~400/frame heap allocations, 3× `O(N²)` linear scans in `temporal_note_skinned_draw()`, ~1,350 uncontended `clock_gettime` syscalls/frame in `take()`, 168 tiny `VkBufferCopy` entries, and GPU-skinning stationary actors whose bone palette did not change from the previous frame.

### Optimizations Applied to Dev Tree (Backups in `_port1125b/before_p3f/`)
1. **`FSR3_PERF3` ([vk_fsr3fi.h](../../gpu/vk/vk_fsr3fi.h), [vk_fsr3fi.cpp](../../gpu/vk/vk_fsr3fi.cpp), [vk_framegen.cpp](../../gpu/vk/vk_framegen.cpp)):**
   - Zero-copy FSR 3.1 FI I/O (`RX_VK_FSR3_ZERO_COPY=0` reverts): passes `hud.scenes[prev].view` / `fg.frames[prev].view` directly as `prev_color` and `set.frame[0].view` directly as `out_view`, eliminating `g.fi_previous_source` + `g.made[0]` (**-16.6 MB VRAM**), eliminating two 1080p `vkCmdCopyImage`s (**-16.6 MB/frame ~500 MB/s**), removing 3 full-queue barriers/frame, skipping the 3 discarded FI passes on reset frames, and overlapping `fade_fit()` concurrently with `P_FI_INPAINTING`.
2. **`FSR3_PERF4` ([vk_framegen.cpp](../../gpu/vk/vk_framegen.cpp)):**
   - When speech-bubble tracking is off, `hb_run()` allocates only `hb_b` + `hb_tab`, clears them to `0` once on creation (`vkCmdClearColorImage`), and runs **0 dispatches and 0 barriers per frame**.
   - Under `fsr3fi_frame()`, speech-bubble tracking now defaults OFF (`RX_VK_FSR3_HUDTRACK=1` or explicit `RX_VK_FG_HUDTRACK=1` re-enables it), saving **23 compute dispatches + 23 barriers + 3.55 M GPU threads/frame** while keeping 100% of HUD-less scene + `HC1` crisp static HUD + `FL1`/`FS2`/`FS6b`/`FS7` fade compositing intact.
3. **`ACT5` ([vk_temporal.cpp](../../gpu/vk/vk_temporal.cpp)):**
   - Replaced ~400/frame heap allocations in `actor_motion()` with persistent scratch buffers; replaced 3× `O(N²)` scans in `temporal_note_skinned_draw()` with generation-stamped 1024-entry `O(1)` hash tables; added `try_lock()` fast-path in `take()`; coalesced contiguous `staged` `VkBufferCopy` regions into 1 copy.
   - Added stationary-actor GPU draw skip (`RX_VK_DLSS_ACTOR_SKIP_STILL=0` reverts): compares current vs previous frame pose bytes (`memcmp`) and skips GPU skinning/draw for actors whose skeleton did not move (mathematically identical to the camera pass already in `s.motion`).
- **Verified:** All 3 modified `.cpp` files passed PS5 Clang `check.py` (`rc 0`), `translator_files.stamp` unchanged (`2ad58d0865030a27`).


---

## 14. Damaged 23.3 GB Dump Stand-In (`DF_STANDIN`) & Global `getenv()` Init Fix (`ENV_INIT`)

### Fixes Applied to Dev Tree (Backups in `_port1125b/before_p3g/`)
1. **`DF_STANDIN` ([nn_fs.c](../../host/nn_fs.c#L430-L545)):**
   - Ported upstream `LongshotMain/game/game_damaged_files.c` into `nn::fs::OpenFile()` (runs right before `CreateFileA()` on read opens).
   - For the 3 textures zeroed in incomplete 23.3 GB (`25,020,741,061`-byte) dumps (`CmnTex_Map_Soil_...Fountain_Floor_D_Nrm.bntx.zs`, `Rock_..._Gate_M_01_Nrm.bntx.zs`, `RBake_Scene_...Stage_G_2_1_d0_t0.bntx.zs`), peeks the first 4 bytes; if not a valid zstd frame, transparently opens the matching intact texture in `/nup/romfs/Tex/` (`CmnTex_Map_Sand_...Fountain_Sand_A_Nrm.bntx.zs`, `Rock_..._Gate_P_01_Nrm.bntx.zs`, `RBake_Scene_...Stage_G_2_2_d0_t0.bntx.zs`) and logs once per file.
   - Fixes the invisible glowing fountain grotto floor/walls (plus the water dungeon gate & the last stage) and stops the game's background 15×/sec 10.8 MiB preload retry loop. Complete 23.8 GB dumps and mods/overlays are untouched. Revert switch: `HOS_DAMAGED_STANDIN=0`.
2. **`ENV_INIT` ([vk_draw.cpp](../../gpu/vk/vk_draw.cpp), [vk_vma.cpp](../../gpu/vk/vk_vma.cpp), [vk_internal.h](../../gpu/vk/vk_internal.h), [vk_replay.cpp](../../gpu/vk/vk_replay.cpp)):**
   - Converted all 6 file-scope C++ global `getenv()` initializers (`RX_VK_STREAM_MB`/`RX_VK_STREAM_GROW_OFF`, `RX_VK_IMAGE_BLOCK_MB`, `RX_VK_PROF_ALL`/`RX_VK_SLOW_LOG`, `RX_VK_PARLOCK_SPIN`, `RX_VK_BLOCK_PROBE`, `RX_VK_SHOT_W`/`RX_VK_SHOT_H`) to lazy function-local `static const` accessors so they are read **after** `main()` calls `load_longshot_env()` instead of at static-init time.
- **Verified:** PS5 Clang `check.py` passed (`rc 0`, 4 of 4) on `host/nn_fs.c`, `gpu/vk/vk_draw.cpp`, `gpu/vk/vk_vma.cpp`, and `gpu/vk/vk_replay.cpp`; `translator_files.stamp` unchanged (`2ad58d0865030a27`).


---

## 15. `74.log` Analysis, `CM2b` Cubemap Round Alignment, `LIGHT_HIST`, & `RX_VK_FLASH_DIAG`

### `74.log` Results
- **`DF_STANDIN` confirmed live on PS5:** the glowing fountain grotto floor/walls fixed; `L6223` also caught and substituted `Rock_..._Gate_M_01_Nrm.bntx.zs` → `Rock_..._Gate_P_01_Nrm.bntx.zs`.
- **`ACT5` + `FSR3_PERF3`/`FSR3_PERF4` verified:** `actor motion` CPU dropped to **`0.485–0.939 ms/frame`** (was `1.21–2.32 ms`), skipping up to **`12,287` still-actor GPU draws per 600 frames** (`22%`), and FSR 3.1 FG held `300/300`–`302/302` frames on time (`0` late) across normal play.
- **Cause of the open field slowdowns in `74.log`:** `RX_VK_CUBEMAP_EVERY=1` tripled reflection cubemap draws (`2,853–3,411 draws`, `23.7–24.6 ms` GPU, `21.9–22.8 ms` CPU → `28.1–29.0 fps`), vs `1,855 draws / 20.0 ms GPU / 15.9 ms CPU` with `=3` in `73.log`.
- **Water flash stopped** with `RX_VK_CUBEMAP_EVERY=1` + `HOS_LIGHT_LAG=1`; **the drum boss still flashed 15 Hz** (and `L8762` showed `light: 2000 records not of the frame before; 4 taken, 1996 left out (older or newer)`).

### Applied to Dev Tree (Backups in `_port1125b/before_p3h/`)
1. **`CM2b` ([vk_draw.cpp](../../gpu/vk/vk_draw.cpp#L6625-L6655)):**
   - Fixed `cubemap_face_skipped()`'s round desync: previously `round_turns++ / 12` ticked through the 90-frame `settling` window (`90 % 12 = 6` = half a round), splitting Cube A and Cube B across draw/skip boundaries so the two water-reflection cubes held different moments -> 15 Hz water flash. Now every round aligns strictly to `(first_cube_gpu, layer 0)` so Cube A + Cube B always update or skip together, letting `RX_VK_CUBEMAP_EVERY=3` run fast without water flash.
2. **`LIGHT_HIST` ([game_light_stamp.c](../../host/game_light_stamp.c#L19-L48)):**
   - Breaks down rejected light records on the existing `n % 2000 == 0` line (`stamp0`, `behind2`, `behind3_8`, `newer`, `other`, plus sample `stamp`/`want`).
3. **`RX_VK_FLASH_DIAG` ([vk_draw.h](../../gpu/vk/vk_draw.h#L90), [vk_draw.cpp](../../gpu/vk/vk_draw.cpp#L4530-L4798), [vk_replay.cpp](../../gpu/vk/vk_replay.cpp#L5869)):**
   - Zero-cost when unset. With `RX_VK_FLASH_DIAG=1` (every 300 presents = 10 s; or `=150` every 5 s), captures 4 consecutive gameplay frames (`f0..f3`) and logs every exact period-2 (`f0 == f2 && f1 == f3 && f0 != f1`) alternation across render passes, bound textures, handle tables, storage buffers, uniform buffers, and counters (`[FLASH_DIAG]`).


---

## 16. Oneshot Root Cause & Real Fix for the drum boss + Water 15 Hz Flash (`HANDLE_ALIGN`) & Fast 60 FPS NPC Bubbles/Pickups (`HB3`)

### Root Cause Caught by `[FLASH_DIAG]` in `75.log` (the drum boss) & `76.log` (the river Waterfall)
- Both `75.log` (`L4437–L4481`) and `76.log` (`L3503–L3514`) showed the **exact same 15 Hz period-2 failure** on every lighting/water shader:
  - **Even frame (`f0`, `f2`):** Clustered light table SSBO at `0x53b762000` (`addr % 256 == 0x00`), size `0x18040` → `handle_table_live_count` = `46` (the drum boss) / `14` (the river), **`nn_sum = 39` / `2` valid light/shadow textures bound**, `depth_dummy = 1,375`.
  - **Odd frame (`f1`, `f3`):** Clustered light table SSBO at **`0x53b77a040` (`addr % 256 == 0x40 = 64 bytes`!)**, bound size `0x18080` → **`nn_sum = 0` (ALL 39 / 2 light/shadow textures LOST!!)**, `depth_dummy = 3,520` (`+2,145` depth dummies on every odd frame!).
- **Exact mechanism (PS5-specific 256-byte SSBO alignment bug):**
  - On PS5 (`vk_main.cpp:296`), `storage_binding_align() == 256`, so Eden's `global_memory_to_storage_buffer_pass.cpp` (`StorageOffset`) bakes `(raw_addr & 0xFF)` (`+0x40`) into every SSBO load offset — **including `handle_programs`**.
  - `vk_shader.cpp:798` (`stage_storage_base`) returned **raw `addr`** (`0x53b77a040`) instead of **`addr & ~(storage_binding_align() - 1)` (`0x53b77a000`)**, **double-adding `+0x40` (+64 bytes off into garbage)** on every odd frame!
  - `vk_draw.cpp:4865` (`handle_table_live_count`) also tested `off0 - 16 >= off1 - off0` without subtracting `(base & (salign - 1))`, causing it to reject the odd-frame table too.

### Fixes Applied to Dev Tree (Backups in `_port1125b/before_p3i/`)
1. **`HANDLE_ALIGN` ([vk_draw.cpp](../../gpu/vk/vk_draw.cpp#L3730-L3800), `#L4934`, `#L5329`):**
   - Implemented `stage_handle_aligned()` and `stage_handles_aligned()` directly in unstamped `vk_draw.cpp` (keeping `vk_shader.cpp` and `translator_files.stamp` untouched!) with `aligned_base = raw_addr & ~(storage_binding_align() - 1)`.
   - Fixed `handle_table_live_count()` to subtract `align_rem = (uint32_t)(base & (storage_binding_align() - 1))` from `off0`/`off1` while reading the table header at raw `base`.
   - Kills BOTH the drum boss 15 Hz flash AND the river water 15 Hz flash at their exact root cause (`RX_VK_HANDLE_ALIGN_FIX=0` reverts).
2. **`HB3` ([fg_hud_track.comp](../../gpu/vk/shaders/fg_hud_track.comp), [fg_hud_track_comp_spv.h](../../gpu/vk/shaders/fg_hud_track_comp_spv.h), [vk_framegen.cpp](../../gpu/vk/vk_framegen.cpp#L1625-L1705)):**
   - Added `mode 10` (`COMPACT`) + `vkCmdDispatchIndirect` (`hud.hb_ind`, 48 bytes) + `tab` row 4 so idle frames launch **0 workgroups** (instead of `53,760` WGs / `3.44 M` threads) and moving speech-bubble/pickup frames launch **~20–40× fewer workgroups**.
   - Cut `PROP` (`mode 2`) from 16 → 10 rounds (`2^10 = 1,024` cell hops > 4× 1080p width), bound pipeline/descriptors once instead of 17×, lowered minimum solid-sample threshold `40 → 16` so smaller floating coin/item popups over the hero track smoothly at 60 fps too, and re-enabled `hb_run()` by default under FSR 3.1 FI (`RX_VK_FSR3_HUDTRACK=0` disables).


---

## 17. `77.log` Hitch/Drop Breakdown, `HB4` Smooth 60 FPS Bubble Tracking, & Enriched `RX_VK_SLOW_LOG`

### `77.log` Findings (the drum boss Confirmed Fixed!)
- **`HANDLE_ALIGN` verified on PS5:** the drum boss 15 Hz flashing is completely fixed with **zero CPU overhead** (`1.79 µs/draw` vs `1.78 µs/draw` in `74.log`).
- **Castle Market repeated enter/exit (`L8883–9518`):** Expected memory-guard safety behavior. Repeated zone transitions pushed free direct memory below `HOS_PS5_MEM_LOW_MB=384` (`353 → 188 MiB`), firing `[ps5] memory guard: emergency` to downgrade new ASTC textures to `32 texels` (`12,600 → 14,200`) rather than OOM-crashing, then restoring them gradually (`RX_VK_RESTORE_N=4` once free > `832 MiB`).
- **Sudden-turn hitches & drop spots (`798` `> 40 ms` present intervals; `342` hidden inside 120-frame averages):**
  - **Area-entry BC CPU unswizzle (`L738–746`):** Single `232 ms` upload frame from 3 large BC textures unswizzled on CPU (`4096×4096 NVN 0x4b` 16 MB = `113 ms`, two `2048×2048×3 NVN 0x50` 12 MB = `50 + 37 ms`).
  - **Sudden-turn ASTC bursts (`L221–240`, `L5608`):** Streaming `+200 MB` of ASTC textures in 2 s triggers `43–131` texture retires (`vkDestroyImageView` `35–49 ms`, `vmaDestroyBuffer` `30 ms` on recorder thread), ASTC upload-budget spillover (`267–329` deferred), and `RX_VK_PIPE_AREAS` pipeline rebuilds (`937` of `3,524` dropped pipelines recreated).
  - **Heavy draw/GPU spots (`L3031`, `L1627`):** `3,500–4,075` draws / `24–28 ms` GPU / `28 ms` CPU replay near the `33.3 ms` budget at `HOS_RES_SCALE=0.9`.

### Fixes Applied to Dev Tree (Backups in `_port1125b/before_p3j/`)
1. **`HB4` ([fg_hud_track.comp](../../gpu/vk/shaders/fg_hud_track.comp), [fg_hud_track_comp_spv.h](../../gpu/vk/shaders/fg_hud_track_comp_spv.h)):**
   - Frame-by-frame tracking of the user's 60 fps Castle Market video (`f01..f15`) caught why bubbles still felt choppy on slow/medium motion while fast motion was already smooth:
     1. **`f01 → f02 → f03` (`385 → 354 → 389` = `-31 px` backwards jump!):** `+4 px` sat between coarse `6 px` grid points `0` and `+6`, missing 1–2 px white font strokes on exact 1-px `misfit()` so a bogus `-62 px` repeated-letter alias won!
     2. **`f03 → f04 → f05 → f06` (`389 → 389 → 391 → 391` = stuck at 30 fps):** slow `2–5 px` drifts had `e0` of `0.015–0.028` (below `0.03`).
   - Added 5-tap **`misfit_coarse()`** (`q`, `q±(2,0)`, `q±(0,2)` — short-circuited when `q` already matches `m <= 0.08`, keeping `FINE`/`PICK` exact 1-px), a small **distance prior** in `BEST` (`mode 6`, `~0.0003/px`), lowered `e0_min` to **`0.015`** for pieces `< 8000` samples, and tightened `PICK` (`mode 8`) for large jumps (`> 24 px`: `eb < 0.12 && eb < 0.45 * e0`).
2. **Enriched `RX_VK_SLOW_LOG` ([vk_replay.cpp](../../gpu/vk/vk_replay.cpp#L5411-L5447)):**
   - Zero cost when unset; with `RX_VK_SLOW_LOG=45`, logs a single-line per-frame breakdown for every hitch `>= 45 ms` including `other` (`ms - sub - pres` = game CPU / GPU pacing wait), `pres`, `lu`, `upl` + MB, `disp`, `pwait`, `tex_made`, and `dgen` (destroys), directly pinpointing the `342` hidden single-frame hitches.


---

## 18. `78.log` Hitch Root-Cause Breakdown & Four-Pronged Hitch Elimination (`ASTC_NO_IMPORT`, `UPLOAD_GPU_CAP`, `GPU_UNSWIZZLE_BC` + `TILE_SEQ_WC`, `DEAD_SAFE_PACE` + `KR_PACE`)

### Exact Culprits Exposed by `RX_VK_SLOW_LOG=45` in `78.log` (`253` hitches `>= 45 ms`, `217` during gameplay)
1. **Synchronous ASTC pool imports (`5,376` imports = `2,112 ms` total; `18–30.5 ms` `[ps5] guest commit` stalls inside `upload_astc_gpu`):**
   - `upload_astc_gpu()` called `gpu_buffer()`, which triggered synchronous `import_pool()` + `[ps5] guest commit` (`3–30.5 ms`!) to avoid a `0.02 ms` staging `memcpy` of an `83–405 KB` ASTC texture — AND permanently pinned 2 MB of PS5 direct RAM per chunk for one-time-decoded ASTC source bytes!
2. **GPU ASTC decode floods (`88 / 112` = `79%` of `GPU_SLOT/QSUB_WAIT` hitches; `51.6%` of all gameplay hitches):**
   - `RX_VK_UPLOAD_BUDGET_MS=16` only capped CPU time, so a sudden turn crammed `33–97` GPU ASTC-to-BC7/BC1 decodes (`6–20 MB`) into a single frame's GPU command buffer, pushing GPU time to `35–45 ms` and stalling `recording_wait` / `vkQueueSubmit2` for `16–29 ms` on the next 1–2 frames.
3. **Large native BC & uncompressed CPU unswizzle freezes (`633.5 ms` across 12 BC uploads + `76.6 ms` `NVN 0xa`; `381 ms` worst frame):**
   - `4096×4096 NVN 0x4b` (`82–87 ms`), `2048×2048×3 NVN 0x4d`/`0x50` (`46–67 ms`), and `1746×982 NVN 0xa` (`6.9 MB`, `76.6 ms`) all fell back to CPU unswizzling — AND `texture_tiles.h` wrote `line = 0..7` strided by `pitch` into Write-Combined staging memory, thrashing Zen 2 WC buffers.
4. **Recorder-thread drain stalls on dead texture & kept-ready pipeline frees (`~35` steady-gameplay hitches, `15–49 ms`):**
   - `vkDestroyImageView` / `vmaDestroyImage` on already-GPU-completed `dead` textures (`it->value <= completed`) and `vkDestroyPipeline` on `1000` never-bound `kept_ready` pipelines in one frame hit `rec::boundary()` -> `wait_idle()`, spinning the Presentation Thread while draining the entire recorder thread.

### Fixes Applied to Dev Tree (Backups in `_port1125b/before_p3k/`)
1. **`ASTC_NO_IMPORT` ([vk_internal.h](../../gpu/vk/vk_internal.h#L236), [vk_memory.cpp](../../gpu/vk/vk_memory.cpp#L4794-L4825), [vk_texture.cpp](../../gpu/vk/vk_texture.cpp#L1533-L1545)):**
   - Added `gpu_buffer_if_imported()`: `upload_astc_gpu()` only uses zero-copy direct read if the pool is ALREADY imported, otherwise does a `0.02 ms` staging copy instead of a `3–30.5 ms` synchronous `import_pool()` + `[ps5] guest commit` (`RX_VK_ASTC_DIRECT_IMPORT=1` reverts). Also frees hundreds of MB of pinned direct RAM.
2. **`UPLOAD_GPU_CAP` ([vk_texture.cpp](../../gpu/vk/vk_texture.cpp#L2189), `#L2222-L2226`, `#L3966-L3974`, `#L5966-L5967`):**
   - Caps per-frame GPU ASTC decode work at `RX_VK_UPLOAD_GPU_N=12` textures OR `RX_VK_UPLOAD_GPU_MB=4` MB (`0` disables), spreading sudden-turn ASTC bursts across 2–4 frames (`360` textures/s) instead of stalling the GPU for `35–45 ms`.
3. **`GPU_UNSWIZZLE_BC` + `TILE_SEQ_WC` ([block_linear_unswizzle_bc.comp](../../gpu/vk/shaders/block_linear_unswizzle_bc.comp), [vk_texture.cpp](../../gpu/vk/vk_texture.cpp#L1831-L2020), [texture_tiles.h](../../gpu/vk/texture_tiles.h#L19-L36)):**
   - Added GPU compute unswizzler for native BC1–BC7 textures `>= 2 MB` writing into the existing 4 MB `bc_out` VRAM scratch buffer + `vkCmdCopyBufferToImage` in `<= 4 MB` strips (0 extra VRAM; `RX_VK_GPU_UNSWIZZLE_BC=0` reverts), lowered uncompressed GPU unswizzle threshold `8 MB → 4 MB`, and flipped `texture_tiles.h` to `line` outer / `x` inner for 100% sequential Write-Combined staging stores.
4. **`DEAD_SAFE_PACE` + `KR_PACE` ([vk_recorder.h](../../gpu/vk/vk_recorder.h#L401-L403), `#L958-L961`, `#L1022-L1027`, [vk_texture.cpp](../../gpu/vk/vk_texture.cpp#L6138-L6172), [vk_draw.cpp](../../gpu/vk/vk_draw.cpp#L13591-L13630)):**
   - Added `rec::DeadSafe` scope to skip unnecessary recorder-thread drain on already-GPU-completed `dead` frees (`it->value > 0 && it->value <= completed`) and never-bound `kept_ready` pipelines, paced `dead` frees to `RX_VK_DEAD_PER_FRAME=8` (`32` under pressure), and paced `kept_ready_pressure` from `1000 / 2 s` → `128 / 250 ms`.


---

## 19. `79.log` Verification, Black-Floor Fix (`UPLOAD_GPU_CAP` Off), & Upstream PR #2909 ASTC Weight LUT

### `79.log` Results
- **Confirmed big wins:**
  - `ASTC_NO_IMPORT`: pool imports dropped **`5,376 → 2,048`** (`2,112 ms → 1,114 ms`), **`0 MB`** wasted texture-only imports (`import census`), zero `18–30.5 ms` ASTC `[ps5] guest commit` stalls!
  - `GPU_UNSWIZZLE_BC` + `TILE_SEQ_WC`: `16` big BC textures (`173.7 MB`) unswizzled on GPU in **`32 ms`** (vs `381 ms` on CPU in `78.log`), zero `4096×4096` / `2048×2048` BC CPU freezes, CPU unswizzle hit `2.1 GB/s`!
  - `DEAD_SAFE_PACE` + `KR_PACE`: `vkDestroyImageView` max wait dropped **`35–49 ms → 6.1 ms`**, `1000`-pipeline spikes eliminated, p90 hitch dropped **`85.3 → 69.9 ms`**, worst FPS window improved **`20.0 → 25.5 fps`**.
- **Bug caught by user video (`media_1796222960722_dcbe2ea6.mp4`, `f193.png`) & `79.log`:**
  - `UPLOAD_GPU_CAP` (`12` textures / `4 MB`) deferred **`28,001`** ordinary streamed ASTC textures (7× more than `78.log`'s `3,938`), causing cobblestone floor textures to sample the **black placeholder for 1–2 frames** (`f193.png`) and thrashing `destroy_bump(&kPlaceholderTag)` every frame (inflating peak GPU time `24.2 → 31.0 ms`).

### Applied to Dev Tree (Backups in `_port1125b/before_p3l/`)
1. **Disabled `UPLOAD_GPU_CAP` by default ([vk_texture.cpp](../../gpu/vk/vk_texture.cpp#L3967-L3970)):**
   - Default `RX_VK_UPLOAD_GPU_N=0`, `RX_VK_UPLOAD_GPU_MB=0` (opt-in only) — eliminates all `28,001` black-placeholder floor flashes and descriptor thrashing.
2. **Cherry-picked upstream Longshot #2909 Commit 3 ([astc_decoder.comp](../../gpu/vk/host_shaders/astc_decoder.comp#L395-L460), [astc_decoder_comp_spv.h](../../gpu/vk/host_shaders/astc_decoder_comp_spv.h)):**
   - Replaced per-weight arithmetic with the bit-exact 143-entry `kWeightLut` table (~19% faster GPU ASTC decode on AMD RADV, 0 extra VRAM, 0 extra pipelines, works for BC1 + BC3 + BC7).


---

## 20. `80.log` Oneshot Root Cause of Pause-Menu Exit & Turn-Back Pool Eviction Thrash (`IMPORT_EVICT_FIX`)

### `80.log` Results
- **Confirmed wins:** Black floor flashes **gone**, hitches dropped **`253 → 207`** (`-18%`), median GPU time dropped **`20.0 → 17.6 ms`**, median CPU replay dropped **`14.9 → 12.2 ms`**.
- **Exact root cause of ALL three `101–133 ms` pause-menu exit hitches (`L3770`, `L6098`, `L6500`) AND `1,777` (`10.7 GB`!) live buffer-pool evictions (`L9656`):**
  - On PS5, `system_heap_usage()` (`vk_vma.cpp:644`) returned `used = 64 MB, budget = 64 MB` (`100%` full!) permanently once VMA textures filled `ps5_render_budget()`, even with `1,200–2,400 MB` of free direct RAM.
  - That put `imports_give_back()` (`vk_memory.cpp:5444`) into an infinite eviction loop every 16 submissions, evicting EVERY live buffer pool idle for `> 600` submissions (~3 s of gameplay or ~5 s in a 60 fps menu — including the `213 MB` world mesh pool `0x48b361000` and `80 MB` `0x57ba00000`!), even though unimporting them did not free guest RAM or change `64 of 64 MB`!
  - Exiting the start menu (or turning back after 3 s) then had to synchronously re-import `50–85 ms` of world mesh/actor buffer pools on the Presentation Thread!

### Fix Applied to Dev Tree (Backup in `_port1125b/before_p3m/`)
- **`IMPORT_EVICT_FIX` ([vk_memory.cpp](../../gpu/vk/vk_memory.cpp#L65), `#L101`, `#L146`, `#L2585`, `#L5499-L5580`):**
  - Added non-menu gameplay submission counter `mem_play_value` / `Pool::last_play` so sitting in the pause/start menu NEVER ages live buffer imports (`if (hos_game_menu_open()) return;`).
  - On PS5, replaced the broken `system_heap_usage()` `64 of 64 MB` trigger with real `hos_ps5_direct_room() < ps5_tex_reserve()` (`768 MB`, overrideable via `RX_VK_IMPORT_PRESSURE_MB`) and `6000` non-menu gameplay submissions idle age (`RX_VK_IMPORT_PS5_FIX=0` reverts).
  - Recommended fidelity/hitch middleground in `longshot_env.txt`: `RX_VK_TEX_FIRST_SMALL_MB=16`, `CAP=512`, `BACK_MB=16`, `CALM=4`, `PATIENCE=15`.


---

## 21. `81.log` / `82.log` Verification, 180° the open field Snap-Turn Analysis, `ALPHA_CACHE` + `MT_ALPHA`, & `ASTC_NO_IMPORT` `>= 4 MB`

### `81.log` & `82.log` Results
- **`IMPORT_EVICT_FIX` confirmed on PS5:**
  - Pause-menu exit hitches (`101–133 ms`) **100% FIXED** (user verified!).
  - Pool imports dropped **`5,376` (`2,112 ms`) → `462` (`482 ms`)** in `81.log` / **`212` (`226 ms`)** in `82.log` (**`-91%`**!), and idle live-import evictions dropped **`1,777` (`10.7 GB`) → `0`**!
  - Full-run hitches (`81.log`) dropped **`253` (`78.log`) → `166`** (**`-34%`**!).
- **Remaining 180° snap-turn hitches in `82.log` (`media_1796225940247_d50a91a7.mp4`: rock wall → entire open field vista):**
  - `L964` (`112.1 ms`, `mk=2`, `lu=85.1 ms`, `upl=7.9 ms`): single-threaded `astc_storage_alpha()` scanning all `3.6M` blocks of the `57.8 MB` 90-layer opaque terrain array (`~77 ms`), repeated on restore/remake.
  - `L993 → L998` (`68.2 ms` + `169.7 ms`): `ASTC_NO_IMPORT` staging-copied all `57.8 MB` of that giant terrain array (`39.4 ms` CPU) instead of direct zero-copy import (`~5 ms` once).
  - `L917`, `L1209`, `L2044` (`48–70 ms`): genuine hardware cost of decoding `126–162` brand-new ASTC textures entering the camera frustum in a single 180° snap-turn frame (not caused by `RX_VK_OCC_QUERIES=0`, which only hides objects behind walls/buildings, not behind the camera).

### Fixes Applied to Dev Tree (Backup in `_port1125b/before_p3n/`)
1. **`ALPHA_CACHE` + `MT_ALPHA` ([vk_texture.cpp](../../gpu/vk/vk_texture.cpp#L981-L1045)):**
   - Content-fingerprinted cache for `astc_storage_alpha()` (`0.00 ms` on restore/remake) + 4-thread parallel scan with atomic early-out for storages `>= 2 MB` (`77 ms → ~18 ms` first-time).
2. **`ASTC_NO_IMPORT_BIG` ([vk_texture.cpp](../../gpu/vk/vk_texture.cpp#L1599-L1606)):**
   - Keep `gpu_buffer_if_imported()` for normal `< 4 MB` ASTC textures, and allow zero-copy `gpu_buffer()` for giant `>= 4 MB` ASTC arrays (cuts `#1839`'s `39.4 ms` staging copy down to `~5 ms` once, `0 ms` thereafter).


## 22. `83.log` the fish dungeon Analysis & `flash.log` Cyan/Black Flash Diagnosis + `FS_WAIT` / `CD2` Fixes

### A. `83.log` — the fish dungeon Frame Drops
- **Not enemy density:** steady-state the fish dungeon is very light (`610–860` draws, `13.3–15.6 ms` GPU, `8.5–12.3 ms` CPU).
- **100% first-time dungeon/enemy shader translation & pipeline compilation (`pwait = 116–338 ms`):**
  - `p9302`: `385.3 ms` (`pwait 338.4 ms`), `p13965`: `320.0 ms` (`pwait 292.0 ms`), `p9303`: `259.3 ms` (`pwait 232.1 ms`), `p9101`: `253.3 ms` (`pwait 210.0 ms`), `p15488`: `252.3 ms` (`pwait 199.5 ms`), `p10618`: `206.8 ms` (`pwait 162.8 ms`).
  - Cumulative shader translation climbed `219 ms` (`82.log`) → `2,885 → 5,278 ms` (`83.log`) → `6,100 ms` (`flash.log`). Smooth locked 30/60 once cached.

### B. `flash.log` + `2026-12-02_18-37-51.mp4` — the water king Cyan Flash & Full-3D Black Frame
- **Event 1 (`f0783`, `t=13.05s`, 1 game frame):** Blinding cyan-white HDR bloom explosion localized to the water king's body (`f0782`/`f0784` are FSR 3.1 FG interpolated frames around it; `f0785` shows 2 tiny decaying temporal specular dots, gone by `f0787`), immediately driving the game's HDR auto-exposure down (`mean 22 → 14`) for ~0.8 s. Matches the pre-existing "first water contact after save load" class (PBR wet/specular shader sampling `(0,0,0,0)` deferred placeholder or unready/FP16-overflowing pass right after `area 15` entered at `L785–L786`).
- **Event 2 (`f0852–f0853`, `t=14.20s`, 1 game frame + FG cut/reset hold):** Entire 3D viewport is exact `(0, 0, 0)` while **all HUD elements stay crisp**, snapping instantaneously back to normal on `f0854` (ruling out auto-exposure). Matches `L786` (`RX_VK_PIPE_AREAS=3` evicting 760 pipelines / 533 programs' modules, 51% rebuild rate) + `L794`/`L890` (`12.6` / `2.9 draws left out (not ready)`): `targets_persistent(at)` returned `true` for screen-sized fullscreen post-process / tonemap / 3D-composite targets, allowing `vk_draw.cpp:9650` to skip a fullscreen draw while its pipeline rebuilt.

### C. Fixes Applied (backup `Z:\GAMEremake\_port1125b\before_p3o\`)
1. **`FS_WAIT` (`gpu/vk/vk_draw.cpp:9591, 9659`):** Fullscreen/2D screen-sized color-only draws (`!d.mesh && !d.indirect && d.count > 0 && d.count <= 6 && !at.depth && at.n >= 1 && at.width >= 640 && at.height >= 360`) now wait for their shader/pipeline instead of skipping (`RX_VK_FS_PIPE_SKIP=1` reverts). Eliminates 1-frame pure-black 3D flashes when a fullscreen pass pipeline is cold or evicted by `RX_VK_PIPE_AREAS`.
2. **`CD2` (`gpu/vk/vk_draw.cpp:9016`):** Widened `character_draw()` (`CD1`) from `s.nvattr >= 7` to `s.nvattr >= 4` for `u3` bone palettes so skinned NPCs with fewer vertex attributes never defer their wet/material ASTC textures (`RX_VK_DEFER_CHARACTERS=1` reverts).
- Verified: PS5 Clang `check.py` `gpu/vk/vk_draw.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 23. `hitches.log` Root Cause — Stuck PS5 Memory Guard Emergency (`MG_CLEAR`)

### Diagnosis (`Z:\GAMEremake\declogs\hitches.log`, 2,326 lines)
- **179 slow frames (`> 45 ms`)**, `13.3%` game presents `> 40 ms`, worst **`111.6 ms`**.
- **127 / 179 (`71%`)** were massive GPU/slot waits (`swait = 40–83.5 ms`, `qsub = 30–60.5 ms`) immediately following **150–296 ASTC texture re-uploads (`23–70 MB`)** every few seconds inside the *same* area (zero area loads).
- **Root cause (`host/ps5/win32_ps5.c:1504`):** `[ps5] memory guard` was **permanently stuck in `emergency`** across all 100 seconds of the log (`L6..L1894`, 11 emergency logs) even while free direct memory sat cleanly at **`927–1,137 MiB`** (nearly 2× the `512 MiB` low mark!).
  - Once `hos_ps5_mem_ran_out()` set `mem_trouble = 1`, `mem_trouble` was only ever cleared alongside `parachute_take()` after 10 continuous seconds strictly above `1024 + 128 = 1,152 MiB`. Because steady-state free RAM peaked at `1,137 MiB` (15 MiB shy), `mem_emergency` stayed stuck at `1` forever.
  - While `mem_emergency == 1`, `vk_texture.cpp:6793` bypassed `TH1` aging/caps and **nuked 450–663 live textures every 2–3 s** (`4-frame` emergency age) and flushed the render-target pool (`pool_pressure = 2`), causing an infinite nuke → 200-ASTC-GPU-redecode → 60–111 ms hitch loop.

### Fix Applied (`MG_CLEAR`, backup `Z:\GAMEremake\_port1125b\before_p3p\`)
- **`host/ps5/win32_ps5.c` (`mem_trouble_seq`, `mem_guard`):** Decoupled `mem_trouble` clearing from the 128 MiB parachute retake. Clears `mem_trouble` after `3 s` continuously above `HOS_PS5_TROUBLE_CLEAR_MB` (default `768 MiB`, clamped `>= low * 5 / 4`, `0` = legacy `1024 + parachute`) with no new `hos_ps5_mem_ran_out()` call. Parachute retake stays at `> 1,152 MiB` for `10 s`; `< 512 MiB` low mark and `< 192 / 64 MiB` floor exits are unchanged.
- Verified: PS5 Clang `check.py` `host/ps5/win32_ps5.c` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 24. Full-Resolution Loading & Eager Purge Behind Black-Screen Transitions (`ZONE_FULL_LOAD`)

### Problem
- During black-screen area loads, `ZP4` only purged old-area textures when free RAM was `< 1536 MB` (keeping textures for 90 presents before the load), leaving old maps resident until 30 frames *after* the load (`ZP2`).
- Meanwhile, `TP1` (`RX_VK_TEX_FIRST_SMALL_MB=24`) and `upload_defer` (`RX_VK_UPLOAD_BUDGET_MS=16`) still ran during the opaque black loading screen and its first fade-in frames — downscaling the new area's floor/wall textures to `256×256` and deferring `400–700` ASTC textures, which then took 4–5 seconds to trickle-restore at `8 MB` / 10 presents right in front of the player.

### Fix Applied (`ZONE_FULL_LOAD`, backup `Z:\GAMEremake\_port1125b\before_p3q\`)
- **`gpu/vk/vk_texture.cpp`:**
  1. **Eager old-area purge behind the black screen (`ZP4`):** raised default `RX_VK_ZONE_LOAD_ROOM_MB` `1536 → 3072` and lowered `RX_VK_ZONE_LOAD_KEEP` `90 → 30` presents so old-area textures are purged during *every* black-screen load before the new area allocates.
  2. **Full-size, non-deferred loading behind the black transition (`in_zone_full_load()`):** during `zone_dark_now` + the first `RX_VK_ZONE_FULL_FRAMES` (`20` by default; `0` = off) fade-in frames, bypasses `TP1` small-first downscaling (while direct memory stays above `reserve`, so memory safety is untouched) and `upload_defer`, naturally spending ~0.3–0.6 s extra behind the black screen so floors and walls arrive at full resolution when gameplay fades in. Pause menus (`in_menu`) are excluded; `TP1` and upload budgets remain 100% active during live gameplay/turns.
- Verified: PS5 Clang `check.py` `gpu/vk/vk_texture.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 25. Paired the water king Cyan + Black Flash Solved (`flash_test.log`) & Clean Fix (`PR_WAIT` + `FS_WAIT2` + `PIPE_BRIEF_WAIT`)

### Confirmation (`Z:\GAMEremake\declogs\flash_test.log` & `86.log`)
- **`flash_test.log` (`RX_VK_PIPE_AREAS=0`, `RX_VK_PIPE_SKIP=0`, `RX_VK_EXPOSURE_LOG=2`):**
  - **0 cyan flashes on the water king, 0 black 3D flashes** on the exact reproducible water town run!
  - Exposure stayed rock-solid (`1.0`, `0` NaN/zero across `821` samples); pipeline waits averaged only `0.0–0.3 ms/frame` (`over 40 ms` = `2.8%`).
  - Proves 100% that both flashes were caused by `RX_VK_PIPE_AREAS` evicting cached pipelines (`pr_gone`) and `RX_VK_PIPE_WAIT_MS` defaulting to `0 ms`, causing `vk_draw.cpp:9675` to skip `~0.5–3 ms` cached rebuilds and depth-reading fullscreen passes (`10.8–12.6 draws left out` in `flash.log` / `85.log`).
- **`86.log` (`RX_VK_OCC_QUERIES=1`):** occlusion culling active (`61.7%–74.2%` of queries culled), `30.0 fps` median (captured before `ZONE_FULL_LOAD` rebuild).

### Fix Applied (`gpu/vk/vk_draw.cpp`, backup `Z:\GAMEremake\_port1125b\before_p3r\`)
Keeps `RX_VK_PIPE_AREAS=3` (long-session heap safety) and `RX_VK_PIPE_SKIP` (cold-compile stutter protection) **both ON**, while eliminating the flashes:
1. **`PR_WAIT` (`PipeEntry::cached_rebuild`, `L1350`, `L2815`, `L9670`):** Pipelines evicted by `RX_VK_PIPE_AREAS` (`pr_gone`) or `KR2` (`kr_freed`) are already in RADV's pipeline cache (`~0.5–3 ms` rebuild) and now wait instead of skipping.
2. **`FS_WAIT2` (`L9605`):** Removed `!at.depth` restriction on fullscreen passes (`3–6` verts, `>= 640×360`) so depth-reading deferred/lighting/fog fullscreen passes also wait instead of skipping (`RX_VK_FS_PIPE_SKIP=1` reverts both).
3. **`PIPE_BRIEF_WAIT` (`L3241`):** Defaulted PS5 `RX_VK_PIPE_WAIT_MS` to `6 ms` (was `0 ms`), letting fast cached pipelines finish within 6 ms/frame while still skipping truly cold uncached compiles (`RX_VK_PIPE_WAIT_MS=0` reverts).
- Verified: PS5 Clang `check.py` `gpu/vk/vk_draw.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 26. `90.log` Review, Full `declogs/` Crash Audit & Conservative Codebase Audit (`MX_IX_GUARD` + `PG1b` + `EXT_REF_RACE` + `DECOMMIT_PARTIAL`, 2026-12-02)
- **`90.log` (older build, without `PR_WAIT`/`FS_WAIT2`/`PIPE_BRIEF_WAIT` and `ZONE_FULL_LOAD`):**
  - Performance: `30.0 fps` median, `2,325` median draws (`RX_VK_OCC_QUERIES=1` culling `32.3%–36.6%` of queries), `21.0 ms` median GPU (`25.7 ms` max), `5.8%` presents `> 40 ms` (`390/6675`). Largest spikes were area-load frames (`p6234` 778 ms / 352 MB, `p9112-9113` 253–402 ms / 243 MB, `p10411-10412` 316–326 ms / 258 MB).
  - **End-of-log 1-frame black sky (with clouds still visible):** Isolated to the final 120-frame window (`L5859..L5934`, presents `11160..11280`): `a frame: 0.5 draws left out (not ready), 0.00 waits` (~60 draws skipped while pipelines rebuilt, with 0 ms wait). No `new depth image`, no `memory guard`, no `slow frame` there. **Already fixed** in the current build by `PR_WAIT` + `FS_WAIT2` + `PIPE_BRIEF_WAIT` (6 ms default PS5 wait).
- **Full `declogs/` Crash Audit (all 94 files scanned; 5 genuine crashes found):**
  1. `declogs/2.log` (`nn.npln.Callbac`, `guest 0x878`) & `declogs/9.log` (`nn.npln.Worker`, `guest 0xf8`): pre-`NP1` `nn.npln*` network crashes — **already fixed by `NP1`** (`host/hos_thread.c:629`).
  2. `declogs/21.log` (`NuCachedSource2`, `guest 0x18` = `0x10 + 8` inside `obj_mutex_ix` right after `nn::movie::Initialize`/`IsInitialized`): PS5's `HOS_MUTEX_IX=1` dereferenced `GP(key + 8)` for any `key != 0`, crashing on a bogus `NULL + 0x10` pointer where Windows/Linux (`obj_nockpt`) does not dereference `key`.
     - **Fixed (`MX_IX_GUARD`, `host/nn_os_sync.c`):** Added `mx_ix_valid(key)` (`key >= 0x100000ULL && key < (1ULL << 39) - 0x100`) before `obj_mutex_ix` and `FinalizeMutex`'s zero-store; invalid keys fall back cleanly to `obj_nockpt`.
  3. `declogs/34.log` (`BaseProcExecutor`, `f_800f9cb0` `L_800fa270`, `guest 0x108` = `c->x[8] + 264`, callers `f_800f5ff0 <- f_800eb9c0 <- f_82c3d740`): hit an unguarded 4th site in `f_800f9cb0` missed by `PG1` (`sites 1-3` only guarded `c->x[23]`), right above the existing `if (c->x[0] == 0) goto L_800fa3d8` skip branch.
     - **Fixed (`PG1b` site 6, `recomp/game_patches.py` + `work/lift/sa/gen/code_hot_6.c`):** Guarded `if (!c->x[8]) { hos_game_proc_guard(6); goto L_800fa3d8; }`.
  4. `declogs/50.log` (`Resource Control`, `f_836e4b00`, `guest 0x10` — same crash as `52.log` and `56.log`, still occurring with `HOS_PS5_KEPT_MB=256`): `f_836e4b00` loaded a zeroed vtable pointer (`*(c->x[2] + 0) == 0`) during save/area load and immediately read `vtable + 16`.
     - **Fixed (`PG1b` sites 7–8, `recomp/game_patches.py` + `work/lift/sa/gen/code_044.c` + `host/game_heap_retry.c` `n[16]`):** Guarded both pool-return paths (`if (!c->x[8]) -> L_836e4c18`, `if (!c->x[10]) -> L_836e4b2c`).
- **Conservative Codebase Audit (`host/ps5/`, `host/nn_os_sync.c`, `host/hos_main.c`, `gpu/vk/`):**
  - **`EXT_REF_RACE` (`host/ps5/win32_ps5.c` `swap_chunk`):** `ext_refs[e] = held` was set *after* releasing `window_lock`, while `swap_slot[u]` and `cold_watch[u] = 0` had already published the swapped-out units and woken waiting writers — allowing `swap_restore`/`hos_ps5_decommit` -> `swap_forget` -> `--ext_refs[e]` to underflow `uint16_t` `0 -> 65535` before being overwritten and permanently leaking swap extents. Moved `ext_refs[e]` publication inside `window_lock` (matching `swap_forget`'s `window_lock -> ext_lock` order).
  - **`DECOMMIT_PARTIAL` (`host/ps5/win32_ps5.c` `hos_ps5_decommit`):** Partial head/tail 64 KiB units checked `hos_ps5_unit_backed()` instead of `hos_ps5_unit_data() == 1`, skipping zeroing on swapped-out partial units (so `swap_restore` could return stale non-zero bytes), and `< 64 KiB` discards straddling a 64 KiB boundary skipped zeroing if only one half was backed. Now checks `hos_ps5_unit_data() == 1` per half.
  - Audited `vk_texture.cpp`, `vk_draw.cpp`, `vk_replay.cpp`, `hos_main.c`, `nup_romfs.c`, `hos_sdl_ps5.c` — clean, no speculative edits made.
- Backups: `_port1125b/before_p3s/`. Verified: PS5 Clang `check.py` `rc 0` on `host/ps5/win32_ps5.c`, `host/nn_os_sync.c`, `host/game_heap_retry.c`, `code_hot_6.c`, `code_044.c`; `py_compile` `rc 0` on `recomp/game_patches.py`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 27. `91.log` Hard Hitch Pinpointed & Fixed (`SWAP_TUNE`, 2026-12-02)
- **Hard hitch in `declogs/91.log`:** `L876` (`present 29371: 121.4 ms`, `draw 98.0`, `desc 67.9`, `lu 62.1`, `upl 48.2`, `prog 22.8` with `0 pl`, `0 prog`, only `20 upl / 7.2 MB`), followed 8 frames later by `L879` (`present 29379: 90.7 ms`, `other 69.1 ms`, `0 upl`, `0 pl`, `0 prog`); also `L838` (`1 upl / 2.0 MB` took `12.3 ms` vs `0.2 ms` for `1 upl / 2.0 MB` at `L334` — **61× slower**!).
- **Root cause (`L434`):** Even with **`2,140–2,426 MiB` free direct memory** (0 emergencies, 1,014 MiB largest contiguous free piece), `cold_store` aimed for `HOS_PS5_SWAP_WANT_MB=2560` (watching below `3,584 MiB`) with `HOS_PS5_SWAP_AGE=60` (forced in `host/hos_main.c:513`). It watched `7,060 MiB` (`62,233` SIGSEGVs!), swapped out `1,376 MiB` of active-area `.bntx` textures, shaders, and game data, and forced `363 MiB` (`26.4%`, `~5,808` 64 KiB units) to be synchronously faulted back from `/app0/cache/longshot_swap.bin` at `0.51–8.6 ms` per 64 KiB page (`7.2 MB` = `115` units × `0.51 ms` = `~58 ms` in `lu/upl`, plus `21 ms` reading swapped-out shader code in `prog`, plus `69.1 ms` game-thread readbacks in `other`).
- **Fix (`SWAP_TUNE`, `host/ps5/win32_ps5.c` + `host/hos_main.c`, backup `_port1125b/before_p3t/`):**
  - `HOS_PS5_SWAP_WANT_MB`: `2560 -> 1536` MiB (still 2× `TEX_RESERVE_MB=768`, 4× `MEM_LOW_MB=384`).
  - `swap_watch` arming threshold: `want + 1024 -> want + 512` (`2,048` MiB instead of `3,584` MiB — zero `mprotect` SIGSEGV churn while > 2 GB is free).
  - `HOS_PS5_SWAP_AGE`: `60 -> 180` s in both `win32_ps5.c` and `host/hos_main.c` (`ps5_env_defaults()`); emergency still uses `age / 3 = 60` s and 4× batches.
- Verified: PS5 Clang `check.py` `host/ps5/win32_ps5.c` & `host/hos_main.c` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 28. Held-Object FrameGen Ghosting Fix (`ACT6`) & `log_forest.log` Analysis

### `ACT6` — Rigid 0-Bone Actor Motion Vectors (Held Rocks / Pots / Props)
- **Symptom (`2026-12-02_22-07-16.mp4`):** Objects carried overhead by the hero (rocks, pots) lagged and left a translucent ghost trail behind the hero's hands on FSR 3.1 Frame Generation interpolated frames, while the hero's skinned body remained crisp.
- **Root Cause:** 0-bone rigid props in the game are indexed triangle draws (`!d.mesh && d.indexed && !d.indirect && d.instances == 1`) with no vertex joint/weight attributes (`va4=0, va6=0`, sometimes `nvattr < 7` or `pos.stream != 0`). They store their 3×4 row-major transform in `u1[0x00..0x2F]` (with grid origin at `u1[0x40..0x4B]`) or in bone 0 of a shader-read `u3`/`u4` bone palette when `u1` is identity. `skin_check()` rejected all of them, leaving them with stationary background camera motion vectors in `s.motion`.
- **Fix (backup in `_port1125b/before_p3u/`):**
  - `gpu/vk/dlss_actor.h`: Added `dlss_actor::kRigid = 4096`.
  - `gpu/vk/shaders/dlss_actor.vert` + regenerated `gpu/vk/shaders/dlss_actor_vert_spv.h` (`4303` words): When `(pc.formats & 4096u) != 0u`, skins `p` directly with implicit bone 0 and weight `1.0` without reading vertex joint/weight attributes.
  - `gpu/vk/vk_draw.cpp` (`skin_check`): Added `try_rigid()` (`RX_VK_DLSS_ACTOR_RIGID`, default ON; `=0` reverts) for 0-bone indexed triangle draws (`d.prim == NVN_DRAW_PRIMITIVE_TRIANGLES && d.count >= 12`, no joint attr at `va6`) whose vertex shader `constant_buffer_mask` reads `u1` (NVN cbuf 4). Attaches `u3`/`u4` 1-bone fallback only when the VS actually reads cbuf 6/7 (immune to stale bindings on static terrain).
  - `gpu/vk/vk_temporal.h` & `gpu/vk/vk_temporal.cpp`: Added `temporal_note_rigid_draw()` and a dedicated `s.rigids` / `s.prev_rigids` pipeline (separate from `s.skins` so static scenery never overflows `s.skins`'s 512 cap). Deduplicates prepass + main pass in O(1) before `ub_read()`; in `actor_motion()`, Pass 1 matches stationary scenery bit-for-bit via an O(1) hash table (`0` staging bytes, `0` GPU draws), and Pass 2 pairs only the ~1–20 moving rigids by `dlss_actor::pair_by_place()`, stages `now` + `then` (128 B), and emits `kRigid` actor motion draws. Reported in status line as `, <N> rigid`.
- **Verified:** PS5 Clang `check.py` `gpu/vk/vk_draw.cpp` & `gpu/vk/vk_temporal.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).

### `log_forest.log` Hitch Analysis (New Game, the first forest)
- Clean run (`0` crashes, `0` emergencies, `2,468–2,526 MiB` free direct memory, `PR_WAIT`/`FS_WAIT2`/`ZONE_FULL_LOAD` active; built prior to `SWAP_TUNE`).
- Post-load slow frames (`presents 3077..10624`) are light **`45–57 ms`** hitches with 3 causes:
  1. **~60% GPU-bound `swait` (`12–32.6 ms`):** the first forest's `20–25 ms` GPU baseline colliding with `16–30 MB` ASTC decode bursts (plus `upscaling=2` Lanczos running an unnecessary 1:1 fullscreen pass every frame — switching `upscaling=0` frees GPU headroom immediately).
  2. **~30% `other 17–32 ms` from `cold_store` `swap_watch`:** `3,171 MiB` watched -> `11,626` SIGSEGV touch faults (`L5511`). Already fixed by `SWAP_TUNE` (not yet in this binary).
  3. **2 isolated `prog 14.3–14.7 ms` frames** (`L1375`, `L5078`): One-time `program_pick` slow path.


## 29. Handheld / Cropped-Swapchain FrameGen HUD Ghosting Fix (`HUD1_CROP`)
- **Symptom:** Running the handheld profile (`HOS_HANDHELD=1`, or docked tier-1 `2048x1152` without explicit `HOS_OUTPUT_RES`) broke HUD-less Frame Generation and caused the HUD to ghost.
- **Root Cause:** In handheld mode (`HOS_HANDHELD=1`) and docked tier-1 (`2048x1152`), `host/nn_applet.c` leaves `hos_output_size()` at `2560x1440`, so the game allocates its NVN window swapchain texture at `sw x sh = 2560x1440` and presents with a crop rectangle (`w x h = 1536x864` handheld / `2048x1152` tier-1). Meanwhile, the game's post-upscale picture (`hud.picture`, `NVN 0x3f`) can be sized to the cropped active picture `w x h` rather than the full backing swapchain `sw x sh`. `hud_scene()` in `gpu/vk/vk_framegen.cpp` strictly required `hud.pw == sw && hud.ph == sh`, rejecting every frame (`0 of 600` HUD-less) so FSR 3.1 FI interpolated the HUD directly into the scene.
- **Fix (backup in `_port1125b/before_p3v/`):**
  - `gpu/vk/vk_framegen.cpp` (`HudState`, `hud_scene`): Accept `hud.picture` when it matches the full swapchain (`hud.pw == sw && hud.ph == sh`), the cropped active picture (`hud.pw == w && hud.ph == h`), or a backing target containing `(x0+w, y0+h)`. Size `hud.after[k]` and its `vkCmdCopyImage` to `hud.pw x hud.ph`, use `(0, 0)` offset into `hud.before`/`hud.after` when `hud.picture` is already `w x h`, reset `hud.prev` if the offset changes, and log any remaining size mismatch every 600 presents for instant diagnosis.
- **Verified:** PS5 Clang `check.py` `gpu/vk/vk_framegen.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 30. Static Boulder Cross-Pairing Fix (`ACT6b`, from `rocks.log` & `2026-12-02_22-51-41.mp4`)
- **Symptom (`2026-12-02_22-51-41.mp4` frame 344 / `5.73s` & `rocks.log`):**
  - On interpolated frame 344 (between clean real frames 343 and 345), the static boulder by the first forest sign ripped in half with a black tear across the middle.
  - `rocks.log` showed `734`, `105`, and `186` rigid motion draws across 1,800 frames even though the hero wasn't carrying/throwing anything.
- **Root Cause:** the first forest clusters multiple overlapping copies of the same rock mesh ~1.0–1.5 world units apart (with different scales and rotations). When `RX_VK_OCC_QUERIES=1` / frustum / LOD popped one copy in or out for 1 frame, `ACT6` Pass 2 (`pair_by_place` with `reach = 2.0`) falsely paired the static boulder with its neighboring rock copy, projecting its vertices across the neighbor's different scale/rotation/position and writing bogus 40-px motion vectors into `s.motion`.
- **Fix (`ACT6b`, backup in `_port1125b/before_p3w/`):**
  - `gpu/vk/vk_temporal.cpp`: Hardened `ACT6` Pass 2 with 4 invariants:
    1. Tighter rigid reach: `rigid_reach = min(reach, 0.85)` world units/frame (`RX_VK_DLSS_ACTOR_RIGID_REACH` override) — ~4× the hero's running speed, below boulder cluster spacing.
    2. Scale invariance per axis: `<= 1%` (multi-copy) / `<= 2%` (lone).
    3. Rotation continuity per axis: `dot >= 0.90` (~25° max/frame, multi-copy) / `>= 0.85` (~31°, lone).
    4. 2-frame continuous-motion gate (`rn.moving` + `rp.moving`) for multi-copy models (`total_copies > 1`): completely blocks 1-frame culling/LOD swaps even between identical clones, while held rocks/pots/thrown props still track cleanly from frame 2 onward.
- **`SWAP_TUNE` verified in `rocks.log`:** `cold store: 0 MiB written out, 0 MiB of watching, 3,476 MiB free (aim 1536)`, `GPU-bound wait 0.1–0.4 ms`, `600/600` HUD-less FSR 3.1 FI, `0` emergencies.
- **Verified:** PS5 Clang `check.py` `gpu/vk/vk_temporal.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 31. `100.log` the first forest Overlook CPU Analysis & `ACT6c` Syscall/Identity-Chunk Fix
- **Findings in `100.log` (Base 25.5 FPS / 52 FG on handheld profile):**
  - **100% CPU-bound on `hos Presentation Thread`** (`submit 34.86 ms`, `GPU time 17.3 ms`, `GPU-bound wait 0.3 ms`). Handheld profile only reduces GPU pixels, so it cannot raise FPS when this vista submits **`4,507 draws/frame`** (vs `960–1,525` locally in `rocks.log`).
  - **Verified earlier fixes working cleanly in `100.log`:** `HUD1_CROP` (`600/600` HUD-less FSR 3.1 FI on handheld!), `ACT6b` (`0 rigid` false static draws across 1,800 frames!), and `SWAP_TUNE` (`0 MiB` watched/swapped, `3.26 GB` free).
  - **Regression found (`+4.8 ms/frame` in `actor motion`):** `actor motion` jumped from `0.74 ms/frame` (pre-`ACT6`) to **`5.585 ms/frame`** on `4,507` draws (driving Presentation Thread kernel time to `system 19%` = ~7.4 ms/frame) because:
    1. `temporal_note_rigid_draw()` and `temporal_note_skinned_draw()` called `std::chrono::steady_clock::now()` (`clock_gettime` syscall on PS5) twice per draw (~6,000 syscalls/frame).
    2. Static world-space terrain/cliff/house chunks (`u1[0x00..0x2F] == identity && k.bones == 0`) were still running `det3x3`, `pose_hash`, second mutex lock, `s.rigids.push_back`, and `actor_motion()` Pass 1 probing.
- **Fix (`ACT6c`, backup in `_port1125b/before_p3x/`):**
  - `gpu/vk/vk_temporal.cpp`:
    - Replaced `std::chrono::steady_clock::now()` with `prof_now()` (invariant RDTSC, ~5 ns, 0 syscalls) in `Timed`, `temporal_note_skinned_draw()`, and `temporal_note_rigid_draw()`.
    - Immediately skip `ident && k.bones == 0` static world chunks after `ub_read()`, caching `dh` with `UINT16_MAX` in `rigid_dedup` (`kRigidTab` raised `4096 -> 8192`) so main-pass redraws skip `ub_read()` too.
- **Verified:** PS5 Clang `check.py` `gpu/vk/vk_temporal.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 32. `101.log` Hard Crash (`SIGSEGV` at `0x1000000010`) — `PG1c` Awareness `ObjArray` Freelist Guards
- **Crash in `declogs/101.log` (L205–257):**
  - **Thread:** `BaseProcExecuto` (tid `102503`), `SIGSEGV` writing `0x1000000010` (`guest_base 0x1000000000 + 0x10`), `rax = 0`, `r14 = 0x1000000000`, `rcx = 0x565d3c0e8` (valid source entry).
  - **Symbolized stack (against `work/ps5/link/llvm-pie.elf`, +0x10 fself offset):**
    - `f_83226b50` (`work/lift/sa/gen/code_040.c:294848`, `recomp_store32_sp(c, c->x[22] + 16, c->x[10])`)
    - ← `f_800f9cb0` (`code_hot_6.c:36000`, `lr = 0x800fa6c8`) ← `f_800fa720` ← `f_800eb9c0` ← `f_82c3d740` ← `f_8004ab40` ← `f_8004aae0` ← `site_call` ← `f_80df2680` ← `f_80df25c0` ← `f_834a2ee0`
  - **Same `BaseProcExecutor` AI-awareness job chain** as `PG1` (sites 1–5, `66/69.log`) and `PG1b` (site 6, `34.log`).
- **Root Cause:**
  - `f_83226b50` inlines `sead::ObjArray::emplaceBack` on a double-buffered per-actor awareness list (`{count, cap, array, free_list_head, pool_base}`). It checks `count < cap`, pops `x22 = slot->free_list_head`, and explicitly tests `if (c->x[22] == 0)` to skip advancing `free_list_head = x22->next` — **but then falls straight through to `L_83226ba4` and writes through the null `x22` (`x22 + 16`)**.
  - Because `free_list_head` is popped **before** `memcpy` + ~60 stores and **before** `slot->count++` without a lock, concurrent `BaseProcExecutor` execution under `HOS_VCORES=0` (or an exhausted/reset freelist with `count < cap`) can drain `free_list_head` to `NULL` while `count < cap` still passes.
  - Audited all callers of the per-frame awareness bump allocator (`f_800faf10`) and found **3 identical sibling inlined freelist pops** with the exact same fall-through bug: `f_83228c90` (`code_040.c:298314`, called 3× right above `f_83226b50` in `f_800f9cb0`), `f_800fad00` (`code_000.c:112448`, called by `f_800fb050`), and `f_800fb340` (`code_hot_5.c:55784`, already in `PG1`).
- **Fix (`PG1c`, backup in `_port1125b/before_p3y/`):**
  - `recomp/game_patches.py` (extended `PG_SITES` from 8 → 12 sites; updated `report()` expected count to 12) + applied via `game_patches.patch_proc_guard()` to `work/lift/sa/gen/code_040.c`, `code_000.c`, `code_hot_5.c` + updated doc comment in `host/game_heap_retry.c`:
    - **Site 9 (`f_83226b50` `L_83226ba4`, `code_040.c`):** `if (!c->x[22]) { hos_game_proc_guard(9); c->x[20] = c->x[21]; goto L_83226c90; }` (cleanly returns `0`, matching `count >= cap`).
    - **Site 10 (`f_83228c90` `L_83228e68`, `code_040.c`):** `if (!c->x[27]) { hos_game_proc_guard(10); c->x[20] = 0; goto L_83228f80; }` (cleanly returns `0`).
    - **Site 11 (`f_800fad00` `L_800fad9c`, `code_000.c`):** `if (!c->x[27]) { hos_game_proc_guard(11); goto L_800fae68; }` (cleanly exits copy loop and returns `dst_slot`).
    - **Site 12 (`f_800fb340` `L_800fc4f0`, `code_hot_5.c`):** `if (!c->x[24]) { hos_game_proc_guard(12); goto L_800fc5c8; }` (cleanly skips entry, matching `count >= cap`).
- **Verified:** `game_patches.patch_proc_guard()` matched `12/12` sites across `work/lift/sa/gen/code_*.c`; PS5 Clang `check.py` `host/game_heap_retry.c` `rc 0`; PS5 Clang `-fsyntax-only` on `code_040.c`, `code_000.c`, `code_hot_5.c` clean; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 33. `103.log` `pwait` Hitch Cap (`PR_WAIT_CAP`) + Docked Per-Subsystem Handheld LOD/Foliage/Fog Env Switches (`HK1`)
- **Hitch Diagnosis (`declogs/103.log`):**
  - All 6 worst hitches (`>53 ms`) and all 11 `pwait > 6 ms` frames in `103.log` (notably L921 present `13248`: **`181.7 ms`** with **`pwait 125.5 ms` for `10 pl`** causing the 60 → 43 FPS drop, and L98 present `12028`: **`140.9 ms`** with **`pwait 106.7 ms` for `2 pl`**) were caused by `PR_WAIT` (`gpu/vk/vk_draw.cpp:9716`).
  - Because `RX_VK_PIPE_AREAS=3` (`PR1`) and `KR2` mark evicted 3D mesh pipelines `pe->cached_rebuild = true`, `PR_WAIT` forced `may_skip = false`, bypassing the `6 ms/frame` `PIPE_BRIEF_WAIT` ceiling and calling unbounded `wait_for(pe->ready)` on **100%** of evicted 3D mesh draws (`247/257` pipelines = `893 ms` total wait in `103.log`, vs `2.9%–3.8%` = `40–110 ms` pre-`PR_WAIT`).
- **Fix A (`PR_WAIT_CAP`, backup in `_port1125b/before_p3z/`):**
  - `gpu/vk/vk_draw.cpp:9715-9736`: Default `pr_rebuild` OFF (`RX_VK_PR_PIPE_WAIT=1` opt-in for old unbounded wait) so evicted 3D mesh pipelines flow through `PIPE_BRIEF_WAIT` (`6 ms/frame` cap — 1–3 fast cached pipelines still finish in-frame with zero pop-in, while a 10-pipeline burst or slow driver rebuild caps strictly at `<= 6 ms`), while keeping `FS_WAIT2` (`fullscreen_pass`) unconditionally blocking so there are zero 1-frame black/cyan flashes.
- **Fix B (`HK1` — Docked + Independent Handheld LOD / Foliage / VolumeFog Env Switches, backup in `_port1125b/before_p3z/`):**
  - Audited every reference to the `nn::oe::GetOperationMode` singleton (`0x84eb7dd8`, GOT `0x84ca2e00`) and all 3 graphics parameters (`LodStartDistCoefForHandheld`, `HandheldAggressive`, `VolumeFogResScaleHandheld`) across the lifted binary. Confirmed all 3 are cleanly isolated from display resolution (`f_80ea2f30`), NVN swapchain crop, HUD, and FSR 3.1 Frame Generation.
  - `host/nn_applet.c`: Added thread-safe cached opt-in helpers `hos_handheld_lod()` (`HOS_HANDHELD_LOD=1`), `hos_handheld_foliage()` (`HOS_HANDHELD_FOLIAGE=1`), `hos_handheld_fog()` (`HOS_HANDHELD_FOG=1`), all default `0` (zero behavior change when unset).
  - `recomp/game_patches.py`: Added `HK_SITES` + `patch_handheld_knobs()` (4 sites, checked in `report()`), applied via `game_patches.patch_handheld_knobs()` to:
    1. `work/lift/sa/gen/code_040.c` (`f_831f3200`): `HOS_HANDHELD_LOD=1` forces the handheld LOD branch (`LodStartDistCoefForHandheld`, `720.0f` LOD reference height at `+5392`, and `0.6667` / `1.3333` LOD scales at `+3828`/`+3688`; leaves the resolution-mode check at `L_831f3cb8` untouched).
    2. `work/lift/sa/gen/code_036.c` (`f_82c02a80`) + `work/lift/sa/gen/code_hot_6.c` (`f_80587c80`): `HOS_HANDHELD_FOLIAGE=1` enables `HandheldAggressive` foliage culling and the handheld `LowTree(Impostor)` / undergrowth distance table.
    3. `work/lift/sa/gen/code_002.c` (`f_80491580`): `HOS_HANDHELD_FOG=1` selects `VolumeFogResScaleHandheld` (`0x118c`) instead of Docked `VolumeFogResScale` (`0x1180`).
- **Docked Resolution + FG Audit (`gpu/vk/vk_framegen.cpp:1207-1267`):** Confirmed staying on Docked (`HOS_HANDHELD=0`) and changing 3D render resolution scale (`HOS_RES_SCALE` / Insert menu Resolution) or output resolution (`HOS_OUTPUT_RES`, after restart) will NOT break FSR 3.1 Frame Generation (`HUD1_CROP` supports full, cropped, and sub-rect HUD matching and resets cleanly on size changes).
- **Verified:** `game_patches.patch_handheld_knobs()` matched `4/4` sites (idempotent); PS5 Clang `check.py` `host/nn_applet.c` + `gpu/vk/vk_draw.cpp` `rc 0`; PS5 Clang `-fsyntax-only` on `code_040.c`, `code_036.c`, `code_hot_6.c`, `code_002.c` OK; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 34. `104.log` Analysis — `PK_START_FIRST` + `PK_LRU` + `WORKER_PRIO` (Eliminating `pwait` / `prog` Priority-Inversion Stalls & Redundant Play-File Writes)
- **Overall `104.log` Pacing & Performance:**
  - Frame pacing + `PR_WAIT_CAP` delivered **locked 58–60 FPS (29.0–30.0 base) across 98 of 109 windows (~90% of a 25-minute session)** with `0` late frames and `300/300` frames spaced `12–17 ms` apart in steady state.
  - All 11 sub-29-base windows and the worst hitches (`87–166 ms` `pwait` on 19 frames, `50–72 ms` `prog` on `0` new programs) traced to **two concrete bugs**:
    1. **Inverted pipeline-pack cache lookup (`create_cached`, `gpu/vk/vk_draw.cpp:1178-1219`) + 1-slot `pack_start_cache()`:** Every graphics pipeline build called `pack_start_cache()` (reading 25–40 KB from disk + `vkCreatePipelineCache` — **9,000 parts / 267.7 MB** in `104.log`), then **ignored `start`** and queried empty `g->cache` first (`from_driver` = 1,930 pipelines across play files `695..713`, `0` from start on `play file 712`), causing RADV on-disk shader-cache misses AND writing **35+ MB of duplicate play files** (up to 10.5 MB in `play file 712`) to `/data` (only `2` pipelines actually compiled!).
    2. **PS5 worker priority inversion (`gpu/vk/vk_jobs.cpp:54`):** `mkw_vk worker` threads lowered themselves to `THREAD_PRIORITY_BELOW_NORMAL` (`nice 5` on PS5 via `win32_posix.c`). When `jobs_push()` woke an idle worker, it popped the job before `draw()` reached `wait_for(pe->ready)` (so `jobs_wait` couldn't steal it), and the 6 busy game threads preempted the `nice 5` worker mid-build or while holding `shader_mu` — stalling the Presentation Thread for **89–101 ms on just 3–5 cached pipelines** (`L7768`, `L8177`, `L8242`, `L8442`) and **50 ms in `program_for()` with `0 prog`** (`L4939`), whereas stolen builds running at normal priority took only **1.1–6.1 ms** (`L1594–L2661`).
- **Fixes (backup in `_port1125b/before_p4a/`):**
  - `gpu/vk/vk_draw.cpp` (`PK_LRU`, lines 866–904): Replaced 1-slot `pack_start_cache()` lease with an **8-entry thread-local LRU** (~240 KB/thread, < 1 MB total) to eliminate repeated disk reads when alternating between programs.
  - `gpu/vk/vk_draw.cpp` (`PK_START_FIRST`, lines 1191–1236): Query leased per-program pack cache (`start != pcache`) **first** before empty `g->cache` (`RX_VK_PACK_START_FIRST=0` to disable), turning cached graphics pipeline builds into in-memory hits and eliminating redundant multi-MB play-file disk writes (never touches or grows `pcache`).
  - `gpu/vk/vk_draw.cpp` (`wait_for` diagnostics, lines 9640–9782): Added zero-cost throttled log (`ms >= 20.0`, max 16 lines) tagging `why` (`cp`/`fs`/`ss2`/`!persist`/`wmem`) and `stolen` vs `worker` for any remaining > 20 ms `pwait`.
  - `gpu/vk/vk_jobs.cpp` (`WORKER_PRIO`, lines 58–68): On `#ifdef __PROSPERO__`, keep `mkw_vk worker` at `THREAD_PRIORITY_NORMAL` (`RX_VK_WORKER_NICE=1` for old `nice 5`) to eliminate Presentation Thread priority inversion against the 6 game virtual cores.
- **Verified:** PS5 Clang `check.py` `gpu/vk/vk_draw.cpp` + `gpu/vk/vk_jobs.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 35. FSR 3.1 FG Judder Fixes — Area-Entry Fades & Near-Camera See-Through hero (2026-12-03, `FL2` + `HB5` + `FI_NEAR_GUARD` + `FI_OF_GUARD`)
- **Backup:** `Z:\GAMEremake\_port1125b\before_p4b\` (10 files).
- **Bug 1 — Area-entry fade shift / double-exposure / 30 Hz strobing + 8×8 black-block corruption (Video 2):**
  1. **`FL2` (`gpu/vk/vk_framegen.cpp`, `gpu/vk/shaders/fg_hud_composite.comp`):** `fg_hud_composite.comp` applied the legacy unmoved 3×3 `fade_clamp(x, ml)` (`FS7`, originally for built-in `fg_synth3`) to AMD FSR 3.1 FI's already motion-compensated pixels during fades, clamping fast-moving doorway geometry (`-74 px/frame`) to the unmoved `prev`/`cur` 3×3 envelope (proved pixel-for-pixel on `v2_006`: MAE dropped 22.94 → 10.69, `p95_rgb` dropped 235 → 215 every even frame). `fsr3fi_frame()` now passes `pc.fl = fl ? 2 : -1` (opt-out `RX_VK_FSR3_FADE_CLAMP=1`) to skip unmoved `fade_clamp` under FSR 3.1 FI while preserving it for built-in `synth_pass`.
  2. **`FL2` + `HB5` (`gpu/vk/shaders/fg_hud_composite.comp`, `gpu/vk/shaders/fg_hud_track.comp`):** During fullscreen fades, `fg_hud_track.comp` capped `tab` row 1 at `MAXL = 2047` cells before `sn` reached `25600` (and dark doorway interiors split bright pillars/guide into smaller `< 1600`-cell islands), causing `hb_run` to misclassify the moving 3D scene as a moving HUD bubble (`v2_018`, `v2_022`), bypassing `FL1` (`g != x`) and triggering `linear(s) + T * (m - sc)` black-block blotches. Fixed by: (a) counting true uncapped per-slot cells in `tab[64 + slot, 0]` and rejecting `scells >= 1600u` in `COMPACT` and `PICK`; (b) evaluating `FL1`'s per-pixel fade check in `fg_hud_composite.comp` before `HB1` so pure fading 3D pixels are never hijacked by moving-HUD tracking.
- **Bug 2 — Crawlspace / near-camera see-through hero shredding the corridor (Video 1):**
  - Frame-by-frame analysis of crawlspace entry (`f0115–f0126`) and exit (`f0426–f0486`) showed the game's faded/see-through close-up hero still writes near-camera depth (`< 1.8 m`) into the scene depth buffer even at 0–50% opacity, injecting huge near-plane game MVs (`dlss_prep` + `dlss_actor`) and false disocclusion/inpainting over the visible corridor behind him while AMD's optical flow cleanly tracks the visible RGB corridor (and FSR 3.1's hue-only `NormalizedDot3` + `fDisoccludedFactor` override failed to fall back to OF in monochrome brown dungeons).
  1. **`FI_NEAR_GUARD` (`third_party/fidelityfx-sdk/.../ffx_frameinterpolation_game_motion_vector_field.h`):** Demotes near-camera (`fViewSpaceDepth < 1.8 m`) large-MV (`> 12 px`) pixels whose `prevBackbufferCol` at `uv + MV` mismatches `curBackbufferCol` or lands off-screen to lowest priority (`1u`) and skips secondary-vector raymarching across the screen. Opaque hero matches `prev ≈ cur` and stays untouched.
  2. **`FI_OF_GUARD` (`third_party/fidelityfx-sdk/.../ffx_frameinterpolation.h`):** Zero-extra-fetch dark-aware photometric guard in `P_FI_INTERPOLATE` (for `FrameIndexSinceLastReset() >= 2`): rescues inpainting pixels with crisp `ofColor` when OF matches cleanly, and smoothly blends toward `ofColor` (suppressing inpainting) when `gameMv` and `ofMv` disagree (`> 6 px`), OF has a tight dark-aware RGB match, and `gameMv`'s prev/cur RGB error is substantially worse than OF's.
- **Verified:** All 5 recompiled SPIR-V headers (`fg_hud_composite_comp_spv.h`, `fg_hud_composite_rgba8_comp_spv.h`, `fg_hud_track_comp_spv.h`, `fsr3_fi_interpolate_comp_spv.h`, `fsr3_fi_game_motion_vector_field_comp_spv.h`) passed `glslangValidator` + `spirv-val` (`SPIRV_VAL_ALL_OK`); PS5 Clang `check.py` `gpu/vk/vk_framegen.cpp` + `gpu/vk/vk_fsr3fi.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 36. The magic lens FG Fix (`LENS_FG1`) & Universal Camera-Cut Reset (`CAM_CUT1`) (2026-12-03)
- **Backup:** `Z:\GAMEremake\_port1125b\before_p4c\` (5 files).
- **Bug 1 — the magic lens purple eye jumping/splitting by 80–123 px on movement (`media_1796290715283_3c5ecd85.mp4`, `105.log`):**
  - **Root cause:** the game renders the magic lens purple eye ring + swirl in a single pre-upscale draw (`p.key == 0xd547af983903a518ull`) over a ring mesh with a hole inside the eye, without writing to `cam.depth`. Because it is drawn before `temporal_upscale` / `framegen_hud_before`, `HUD1` cannot separate it, and `dlss_prep.comp` stamps the 3D room's camera motion (`~96 px/frame`) onto the stationary purple eye ring — erasing the real ring at `x = 199..1724` and throwing half-intensity double ghost rings up to `123 px` sideways every interpolated frame.
  - **Fix (`LENS_FG1`):**
    - [vk_draw.cpp](../../gpu/vk/vk_draw.cpp): `LensGuard` snapshots `at.color[0]` immediately before and after `0xd547af983903a518ull` via `temporal_lens_before()` / `temporal_lens_after()` (0 VRAM / 0 GPU cost when the magic lens is not equipped; snapshots are automatically freed in `temporal_idle()` 300 frames after unequipping).
    - [lens_mask.comp](../../gpu/vk/shaders/lens_mask.comp) + [vk_temporal.cpp](../../gpu/vk/vk_temporal.cpp): Runs right after `actor_motion()` on frames where the Lens drew, stamping `motion = (0, 0)` and `depth = near` (`fsr_flip ? 0.9999 : 0.0001`) wherever `max_rgb(|after - before|) > thresh` (default `0.05`, `RX_VK_LENS_FG_THRESH`; opt-out `RX_VK_LENS_FG=0`). This locks the purple ring in place for both the upscaler and FSR 3.1 FI, while FSR 3.1's own depth disocclusion automatically rejects both left/right ghost rings on the 60 FPS moving 3D room right up to the eye border.
- **Bug 2 — Full-pipeline FG audit: missing matrix-based camera cut / teleport / FOV-snap reset (`CAM_CUT1`):**
  - **Root cause:** `vk_temporal.cpp` and `vk_fsr3_inputs.cpp` only set `reset = true` on `now - last > 2`, and `FSR3_CUT1` only checked player follow-camera yaw/pitch (`hos_game_camera`), missing position teleports, fixed-camera room cuts, boss intro cuts, and instant FOV snaps.
  - **Fix (`CAM_CUT1`):** Added `dlss_math::is_camera_cut()` in [dlss_math.h](../../gpu/vk/dlss_math.h) and wired it into both [vk_temporal.cpp](../../gpu/vk/vk_temporal.cpp) and [vk_fsr3_inputs.cpp](../../gpu/vk/vk_fsr3_inputs.cpp) (opt-out `RX_VK_CAM_CUT_RESET=0`). Catches > 30° single-frame rotation/flip, > 67% screen teleport at 4 m, or > 35% instant FOV snap (unit-tested 9/9 scenarios: still, run, the horse, hookshot, 12° pan, 45°/180° cut, 5 m teleport, FOV snap).
- **Verified:** `lens_mask.comp` -> `lens_mask_comp_spv.h` passed `glslangValidator` + `spirv-val`; PS5 Clang `check.py` `vk_draw.cpp` + `vk_temporal.cpp` + `vk_fsr3_inputs.cpp` `rc 0`; `translator_files.stamp == 2ad58d0865030a27` (unchanged).


## 37. Load-List World Unload (`MC1`) & LL1 On by Default (`LL1D`) (2026-12-03)
- **Backups:** `Z:\GAMEremake\_port1125b\before_mc1\` (`game_menu.c`, `vk_texture.cpp`, `vk_memory.cpp`, `vk_draw.cpp`, plus these docs), `before_ll1d\` (`vk_framegen.cpp`).
- **Bug (video `word_unloading.mp4`, `declogs/106.log`):** Start menu → System → Load → back out → close: for ~11 video frames (~6 game frames) the world comes back black/bare (black rock under the hero, bright untextured ground, no minimap), then snaps to normal. The Start menu alone, the Map and the Quest Log never do it (user).
- **Root cause (106.log, twice: `L116–L197` and `L493–L540`):**
  - The Load list's screens are none of `host/game_menu.c`'s known kinds, so `hos_game_menu_open()` drops 250 ms after the System page's last update (`L116`: "menu is gone: back to the cap 30" as the list opens).
  - The list draws no world (< 250 draws a present), so `texture_frame()`'s zone detector took its presents for an area load's dark run: ZP4 "during a load: 1115 textures unused since 30 presents before it let go (800 MB)" (`L157`; the 524 + 524 + 103 retirements at `L128–L137`), ZP2 "a load ended (65 dark presents)" (`L160`) as the System page came back, then PR1 "area 33 entered … 238 pipelines … let go" (`L172–L173`).
  - On closing the menu the world's textures were made again under the upload budget: "306 / 263 / 230 / 36 new ASTC textures left for a later frame" (`L188–L197`) → placeholders on screen. Second time: ZP4 1024 textures (472 MB), area 34 (164 pipelines), 269 + 42 deferred and 200 "made again after an eviction" deferred.
- **Fix `MC1` (`host/game_menu.c`):** a screen of any other kind that starts updating while the pause menu (or a page taken this way) updated within 250 ms and the gameplay HUD is gone (`hos_game_hud_gone()`) is taken as one of the pause menu's pages for as long as it keeps updating with the HUD gone: the save files' Load/Save lists and their dialogs. Never taken: `+0x84c0ffb0` and `+0x84c07b30` (they run during loads), `+0x84c07ec8` and `+0x84c042e8` (they run in play and under the menu): 45.log MT1. The HUD's return lets every taken kind go. New `hos_game_menu_pages()` = `hos_game_menu_open()` or a taken page updated within 250 ms with the HUD gone. Log, once per kind (32 at most): `menu: screens of kind module+0x… opened from the pause menu with the HUD gone, are one of its pages (MC1, HOS_MENU_CHAIN)`: this names the Load list's vtables for the first time. `HOS_MENU_CHAIN=0` reverts.
  - Used only by the memory/world paths: `vk_texture.cpp` (texture ageing, ZP zone detection, `ZONE_FULL_LOAD`), `vk_memory.cpp` (`IMPORT_EVICT_FIX` import ageing and give-back), `vk_draw.cpp` PR1 (`pipeline_area_present`: a menu/page present is no part of a load's quiet run; `RX_VK_PIPE_AREAS_MENU=1` counts them as before). MU1's 60 cap, the FG/FSR 3.1 menu holds and OCM1 keep `hos_game_menu_open()`: unchanged.
  - A save actually loaded from the list still reads as a load once the list stops updating (a loading screen updates none of the taken kinds: 45.log `L341`, only `ffb0`/`07b30` during a load), so ZP4/ZP2/PR1 act on it as before. At boot nothing is taken (the HUD has never been seen).
- **`LL1D` (`gpu/vk/vk_framegen.cpp`):** `RX_VK_FG_LOWLAT` now defaults **ON** (`=0` turns it off). The user: serviceable on the FSR 3.1 FI builds, worth shipping. Code check: LL1 only moves the pacer's present times (the made frame is FSR 3.1's midpoint, the built-in synth's `k/m`; FSR's `delta_time` comes from the temporal chain), no memory, no GPU work. In 74/81/86/90/104.log (LL1 off) the made frame went out ~24–28 ms after the hand-over while its set's GPU work was done at ~20–22 ms; LL1 pulls in 60–90 % of steady windows (~3–6 ms less hold; game-frame median hold 41–44 ms today). Supersedes §5 (1), §8's "`RX_VK_FG_LOWLAT=0` (critical)" and AUDIT §55/§56's attribution: LL1 cannot change a made frame's pixels, so on 12-01 it can only have been cadence (or the RB8 rollback in the same build). **A `RX_VK_FG_LOWLAT=0` line in the console's `longshot_env.txt` still wins: remove it.**
- **Verified:** PS5 Clang `check.py` rc 0 on `host/game_menu.c`, `gpu/vk/vk_framegen.cpp`, `vk_texture.cpp`, `vk_memory.cpp`, `vk_draw.cpp`; `llvm-nm`: `T hos_game_menu_pages` in `game_menu.o`, `U hos_game_menu_pages` (unmangled) in `vk_draw.o`; `.bss` +~140 B; `translator_files.stamp == 2ad58d0865030a27` (unchanged). No shader change: title build only.
- **Next log, check:** opening the Load list logs the MC1 line(s), and there is no "during a load … (ZP4)", "a load ended … (ZP2)" or "area N entered" until a save is actually loaded; "N presents in the game's pause or panel menu did not age the textures" covers the list; closing shows no burst of "new ASTC textures left for a later frame". LL1: the "frames shown on time" lines end "(LL1: the line pulled to it)", "shown … after it was handed over" ~3–6 ms lower, the 12–17 ms share ~96 %, late frames and CU1 cuts not up. MU1 still logs "menu is gone: back to the cap 30" as the list opens (unchanged by design).

## 38. Phase 4: Motion Blur for a Steady 30 (`MB1`) (2026-12-03)
- **Backup:** `Z:\GAMEremake\_port1125b\before_mb1\` (`vk_temporal.cpp`, plus these docs). New: `gpu/vk/shaders/mblur.comp`, `mblur_comp_spv.h`. The FG experiments of earlier today (FI_OF_NEAR, FI_OF_SHIFT, HB6) were all reverted at the user's request; FG is untouched here.
- **What:** the roadmap's Phase 4 fallback, an artifact-free 30: `HOS_PERF_30=1` (existing: game at 30, each frame shown two vblanks) + `RX_VK_MBLUR=50`. Every frame shown is a real game frame; the blur only fills the 33 ms step of a pan. It cannot hide hitches (a late frame stays frozen).
- **How (`vk_temporal.cpp` `mblur_apply`, `shaders/mblur.comp`):** between the engine's evaluation and the output pass (so before the HUD, and before the up_sharpen pass, which then sharpens the blurred copy), the engine's picture is smeared along the chain's motion (camera + skinned/rigid actors, render px scaled to output px, times the shutter, capped), `samples` taps centred on the pixel, dithered (interleaved gradient noise), weighted as McGuire et al. 2012 (foreground sample by its own motion's cone, background by the pixel's, cylinders for both moving; view-distance soft compare at 5 %, depth from the projection's p22/p23, reversed copy handled). A pixel moving under 0.5 px is copied unchanged.
- **Switches:** `RX_VK_MBLUR=<0-100>` shutter % of a frame (unset/0: off; 50 = 180°). `RX_VK_MBLUR_MAX` (48 px), `RX_VK_MBLUR_SAMPLES` (12, 2–32). Off while frame generation makes frames (`framegen_on()`, read only); `RX_VK_MBLUR_FG=1` blurs anyway. No blur on reset/camera-cut frames (no motion).
- **Memory:** one RGBA16F picture at the engine's output size (16.6 MB at 1080p), made only while 64 MB over the reserve + eviction band is free (re-asked 600 frames after a refusal), let go 300 frames after FG takes over, and in `drop_all`. Cost estimate ~0.3–0.6 ms GPU at 1080p, only on moving pixels' taps.
- **Logs:** `vk: motion blur: the 3D smeared along its own motion before the HUD, shutter 50% of a frame, at most 48 px, 12 samples (MB1; RX_VK_MBLUR=0: off)`; refusals and the let-go are logged too.
- **Verified:** `mblur.comp` → `mblur_comp_spv.h` (glslangValidator -V, 2127 words), spirv-val OK; PS5 Clang `vk_temporal.cpp` rc 0 (the HAVE_MBLUR path compiled in); stamp `2ad58d0865030a27` unchanged. Not yet run on console.
- **Next run:** env `HOS_PERF_30=1`, `RX_VK_MBLUR=50`, Frame generation off. Check the MB1 log line, pans smooth with no smearing of a still hero over the background, the status line's GPU time (+< 1 ms). Too strong: `RX_VK_MBLUR=35`; banding/grain on fast turns: `RX_VK_MBLUR_SAMPLES=16`.

## 39. "Fire R2" Prompt Jumping on Made Frames (`HB7`) (2026-12-03)
- **Backup:** `Z:\GAMEremake\_port1125b\before_hb7\` (`fg_hud_track.comp`, `fg_hud_track_comp_spv.h`, `vk_framegen.cpp`, plus these docs). Replaces the reverted HB6 (never built: no build or log between it and its revert).
- **Bug (107.log, video `2026-12-03_14-27-57.mp4`):** the "Fire R2" prompt at the bottom, with its dark see-through band, drawn 20–35 px sideways/down on made frames (single crisp copy: HB3's composite drawing a piece "moving"). Over the hero's moving sword the band's pixels change with the scene, so the prompt misfit staying above HB4's 0.015 a sample and the search found a move fitting the band better.
- **Fix `HB7` (`fg_hud_track.comp` + `vk_framegen.cpp` hb_run):** ZERO (mode 9, `pc.flip` 1) also counts each slot's sharp opaque HUD samples (over 0.25 from the scene and over 0.25 from a right/below neighbour: letters, button glyphs) and how many are unchanged at their place (within 8/255). A piece with ≥ 12 such samples, ≥ 85 % unchanged, is standing still: COMPACT skips it and PICK never moves it. A moving bubble's letters do not match at its old place, so it is tracked as before; pieces that already fit staying are untouched. Two extra err columns (`ew` + 2). `RX_VK_FG_HUDTRACK_EDGE=0`: off. Log: the HB3 line now ends "a piece whose sharp letters stand still is never moved: on (HB7, …)".
- **Verified:** glslangValidator -V (recipe reproduces the old header) 9538 words, spirv-val OK; PS5 Clang `vk_framegen.cpp` rc 0. FSR 3.1 FI, FI_NEAR/OF guards, actor motion: untouched. Not yet run on console.
- **Next run:** the prompt never shifts on made frames; NPC speech bubbles still glide; pickups still float. If a bubble ever steps at 30: `RX_VK_FG_HUDTRACK_EDGE=0` and report.
- **HB7 v2 (same day, r2-judder.log + video 18-03-38, built with v1):** v1 did not catch it: the prompt still moved 2–40 px sideways on made frames (measured frame by frame: horizontal only, alternate frames). v1's "sharp sample" needed 0.25 over the scene, and white letters over a bright sky or shield are not. v2 judges the piece's bright footprint instead: samples that are HUD (2/255 over the scene) with the brightest channel over 0.75 (letters, the button plate; the see-through band is not), in this frame and the one before. ≥ 24 such samples and ≤ 2 % of them bright in one frame only: the piece stands still, never moved. A moving bubble's white plate and text change along its edges (2 px of a 120 px bubble: 3 %). Same columns, flip and switch (`RX_VK_FG_HUDTRACK_EDGE=0`); header 9407 words, spirv-val OK, `vk_framegen.cpp` rc 0 (log text only).

## 40. Additive Effects Shown Whole in Made Frames (`FX1`, opt-in `RX_VK_FG_FX=1`) (2026-12-03)
- **Backup:** `Z:\GAMEremake\_port1125b\before_fx1\` (`vk_temporal.cpp/.h`, `vk_draw.cpp`, `vk_framegen.cpp`, `fg_hudless.comp` + header, `fg_hud_composite.comp` + both headers). New: `shaders/fx_mask.comp`, `fx_mask_comp_spv.h`.
- **Why:** a dead ghost's soul (and the guide, flames) ghosts/doubles under FSR 3.1 FI. 109.log (`RX_VK_DLSS_ACTOR_DIAG=1`): effects are particle draws (`not_indexed n=4` quads, `instances n=12/1920`), which actor motion cannot track (per-particle positions computed in the game's shaders): their pixels carry the background's motion.
- **How:** (1) `vk_draw.cpp`: before the frame's first draw into the scene target that is additive (blend on, dst colour factor ONE), depth-tested, no depth write, colour written: `temporal_fx_before` copies the scene (once a frame; nothing when off). (2) `vk_temporal.cpp` `fx_make_mask` at the upscale: the scene as it ended vs that copy (`fx_mask.comp`): a pixel made brighter in every channel (by > 0.03 + 3 % of it; switches `RX_VK_FG_FX_ABS`, `RX_VK_FG_FX_REL`) and not changed every way (a later opaque draw), grown 2 px, into an R8 mask. (3) `vk_framegen.cpp` `hud_before` copies the mask with the frame's picture (`hud.fxb[k]`), `fg_hudless.comp` writes it into the HUD-less frame's alpha (0 = effect; bit 1 of its pq push constant), (4) `fg_hud_composite.comp`: a pixel an effect lit in the new frame or the one before is the new frame's own scene (then the HUD over it as usual): the effect whole at 30, never two half copies. FSR 3.1 FI itself untouched.
- **Off by default:** without `RX_VK_FG_FX=1` nothing is copied, no images are made, the hud-less alpha stays 1 and the composite does exactly as before. Only while frame generation runs and the temporal chain upscales. Memory: ~15 MB (two scene-size copies + R8 mask) behind the 64 MB-over-reserve guard.
- **Risks to check:** large additive effects (light shafts, big magic) step at 30 over their area; a late opaque draw that only brightens could be taken (white object drawn after the first effect). Log: `vk: fg effects: the frame's additive effects … (FX1, RX_VK_FG_FX; …)`.
- **Verified:** 4 headers rebuilt (glslangValidator -V; composite recipe reproduces the old headers word for word), spirv-val OK; PS5 Clang rc 0 on `vk_temporal.cpp`, `vk_framegen.cpp`, `vk_draw.cpp`; stamp `2ad58d0865030a27` unchanged. Not yet run on console.
- **FX1b (110/111/112.log):** with `RX_VK_FG_FX=1` the whole game's FG looked like 30: the mask took most of the picture (an earlier additive pass, probably lighting or a glow pass, began the snapshot). The mask now counts its pixels on the GPU and is dropped for the frame past `RX_VK_FG_FX_MAX` % (default 8), so it can no longer flatten FG; every 600 frames the log says how much it took and which draw began the run (`… began by program … (FX1b)`), to aim the snapshot at the real effects next. compile rc 0, header spirv-val OK.
- **FX1c (ghost_soul.log: the one frame-wide snapshot took 66–95 %, its run begun by program `04cc08bc7fb9aaa8`, 3540 indices):** each run of additive effect draws is now bracketed and judged alone (`temporal_fx_draw` from `vk_draw.cpp`: scene copied at a run's first effect draw and at the next other draw into the scene; `fx_mask.comp` mode 0 counts the run, mode 1 adds it to the frame's mask only if ≤ `RX_VK_FG_FX_MAX` % (8)). 4 runs a frame max; a run open at the upscale ends there. Log every 600 frames: `vk: fg effects: N run(s) a recent frame: [program count idx/vtx xinst: share% (dropped)] … (FX1c)`. Fixes a deadlock-prone call too (the upscale already holds the chain's lock). 3 TUs rc 0, stamp unchanged.
- **HB_LOG (`vk_framegen.cpp`, `RX_VK_FG_HUDTRACK_LOG=1`):** every 30th tracking set, the moving pieces' data read back and logged a few sets later: `vk: hud track: piece S at (x,y) px, N cells, N samples, staying misfit E, bright B (one frame only C), moved by (dx,dy) (HB_LOG)`. For finding why the still "R2" prompt is moved. Nothing when unset.
- **HB8 (combined-new.log, HB_LOG):** the R2 prompt's piece (root at 840,968 px, 396 cells) was moved by (-15,3) with 473 samples and **0 bright samples listed**: the frame's HUD came to more than the 2047 cells tab row 1 could list, and the prompt's letters were among the cells left out. Its moves and HB7's still test were judged on its see-through band alone (which follows the scene): why HB7 v1/v2 never acted. `hb_tab` is now 8192 wide (8191 listed cells, counts at [8191]), ZERO dispatched over 8192, CLEAR over 8192. HB7's still test then sees the letters. Bubbles: same logic, more of their cells listed. `fg_hud_track` header 9407 words spirv-val OK, `vk_framegen.cpp` rc 0. FX1c in the same log: runs 0.0–1.3 % each, none dropped (frame-wide was 66–95 %).
