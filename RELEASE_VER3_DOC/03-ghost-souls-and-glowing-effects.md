[RELEASE_VER3_DOC](README.md) · Longshot Oberon 3.0.0

# Dead ghost souls, the guide's halo and glows ghosting under frame generation (FX1, off)

## What was seen

A dead ghost's soul (the purple flame that follows you) doubles and smears on the made frames; the guide's halo too when sprinting.

## Why

FSR 3.1 moves each pixel by its motion vector. Characters, held items and moving props get their own motion (actor motion, see 06). The soul is a see-through particle effect drawn additively without depth: `RX_VK_DLSS_ACTOR_DIAG=1` (109.log) showed the effect draws as quads (`not_indexed n=4`) and instanced particles (`instances n=12/1920`). Their positions are worked out inside the game's shaders, so there's no motion of their own to give them; they carry the motion of the ground behind them.

## What was built (RX_VK_FG_FX=1, off)

- Each run of additive effect draws into the scene (blend on, adding, depth tested, no depth written) is bracketed: the scene is copied at the run's first draw and again where it ends (`vk_draw.cpp` → `temporal_fx_draw`).
- `fx_mask.comp` marks the pixels the run brightened, grown 2 px; a run that lit more than 8 % of the picture (a lighting or glow pass) is left out.
- The mask rides in the HUD-less picture's alpha (`fg_hudless.comp`), and the HUD composite shows those pixels from the new frame, like the HUD: the effect at 30, never doubled.

## Result

A first version took one snapshot a frame and the mask covered 66–95 % of the picture (the whole game looked 30). The per-run version kept runs at 0–1.3 %, but each run costs two full-scene copies and two passes, and with a ghost on screen the game juddered. **It ships off.** The guide's halo was never caught (her body has actor motion; the halo is a sprite). Logged: `vk: fg effects: N run(s) a recent frame: [program count idx/vtx xinst: share%] (FX1c)`.

Files: `gpu/vk/vk_temporal.cpp/.h`, `vk_draw.cpp`, `vk_framegen.cpp`, `shaders/fx_mask.comp`, `fg_hudless.comp`, `fg_hud_composite.comp` (+ headers). Off, nothing is copied and nothing is allocated.
