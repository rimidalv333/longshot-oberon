# Env switches for CPU and hitching, and what they cost

All of these are in the profiles at their tested values. For anyone tuning further:

| Switch | Tested | What it does | Cost |
|---|---|---|---|
| `RX_VK_TEX_FIRST_SMALL_MB` | 12 | past this many MB of new textures in a frame, the rest come in small and full size a moment later | more brief low-res textures on fast turns |
| `RX_VK_TEX_FIRST_SMALL_CAP` | 128 | how small those first textures are (64 at least) | blurrier for ~1 s |
| `RX_VK_UPLOAD_BUDGET_MS` | 16 | texture work a frame may take; the rest waits | slower pop-in; under ~8 textures lag on fast turns |
| `RX_VK_TEX_SKIP_MB` | 64 | from what size very large textures lose their top detail level | lower = less work and memory, blurrier big textures up close |
| `RX_VK_CUBEMAP_EVERY` | 6 | the reflection cube redrawn on every Nth turn | reflections update slower; 8 is the most worth it, 12 is ~5 s between updates |
| `RX_VK_PIPE_WAIT_MS` | 6 | how long a frame may wait for a pipeline that isn't ready | 0: no stalls, but one-frame pop-outs and black flashes (seen at 0: the water king cyan, flash.log); 2–3 the middle |
| `HOS_MENU_QUICK_MS` | 30 | how long the L1/R1 quick menu still counts as open | lower = shorter slow moment after it (20 the least) |
| `HOS_MENU_60` | 1 / 0 | menus at the game's 60 | 0: no change of rate around menus, but menus at 30 |
| `RX_VK_SHADOW_MAP_SIZE` | 75 | static shadow map size: **only 50, 75 or 100** | 50 frees ~90 MB more, shadows of grass and branches go blocky |
| `HOS_RES_SCALE` | 0.9 | the 3D's share of the output | GPU only: the hitches aren't GPU-bound (17.5 ms of 33) |

Don't touch: `RX_VK_TEX_MAX_DIM` (2048 crashes the console), the shader cache lines, `RX_VK_PIPE_AREAS`,
`RX_VK_READBACK_LATE`. Don't use: `RX_VK_UPLOAD_GPU_N/_MB` (28,000 black floor flashes in 79.log), lowering
`RX_VK_DEAD_PER_FRAME` (memory back slower, more eviction hitches). Frame generation's own switches (actor motion, HUD
tracking) change how the 60 looks: leave them.

Diagnostics, all off by default: `RX_VK_SLOW_LOG=45` (a line per frame over 45 ms), `RX_VK_DLSS_ACTOR_DIAG=1` (draws the
actor motion skips, 48 at most, first seen first), `RX_VK_FG_HUDTRACK_LOG=1` (what the HUD tracker moved and why),
`RX_VK_DLSS_DEBUG=motion` (the motion as the picture). They need `HOS_KLOG=1` to reach the log.
