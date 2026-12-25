# Findings, 3.0.0 (December 2026)

Short version of what we learned getting 3.0.0 out. The details are in the other files here.

**Frame generation**
- FSR 3.1 frame interpolation on the HUD-less 3D, with the HUD laid over whole, is what ships: a locked 30 shown at a
  steady 60 (97% of frames 12–17 ms apart in the test runs). Anything it moves needs motion of its own; what has none
  (see-through particles: ghost souls, the guide's halo, sparkles) can ghost. That's the remaining limit, not a bug to toggle.
- Effects as HUD (`RX_VK_FG_FX=1`) works in principle but costs too much per frame with a ghost on screen. Off.
- The R2 / Shoot Arrow prompt shudder was the HUD tracker listing only 2,047 HUD cells: the prompt's letters were left
  out and the tracker judged it by its see-through band. Fixed (8,191 cells + a "bright part stands still" rule).
- Two blind fixes for it didn't work before a log of the tracker's own numbers (`RX_VK_FG_HUDTRACK_LOG=1`) showed the cause.
  Measure first.
- Crawlspace smear: the 2.x guards stay. A narrower guard fixed the far room and broke the ghost; reverted.
- Low latency pacing (`RX_VK_FG_LOWLAT`) is on in the code, but the profiles ship 0 (steadier).

**A smoothed 30**
- There is no artifact-free way to make 30 feel like 60: every in-between frame is a guess, and rendering a real one
  costs a second frame of GPU time that isn't there. The raw 30 profiles use a light motion blur (`RX_VK_MBLUR=15`)
  instead. It can't hide hitches.

**Memory and the world**
- Going to the Load list from the pause menu read as an area load (the list draws no world) and unloaded the world's
  textures. Fixed: screens opened from the pause menu count as its pages.

**Hitches and switches**
- What's left of the hitching is CPU work, texture uploads and the odd shader pipeline, not the GPU (17.5 ms a game
  frame of 33 at 30). The profiles carry the tested values: smaller first textures on sudden turns, fewer cubemap
  redraws, a 6 ms pipeline wait (0 brings back one-frame pop-outs and black flashes).
- `HOS_MENU_QUICK_MS=30` shortens the slow moment after the L1/R1 quick menus; `HOS_MENU_60=0` removes it (menus at 30).
- `RX_VK_SHADOW_MAP_SIZE` only takes 50, 75 or 100.

**The builder**
- Players with good dumps were told theirs was wrong: the hash check is skipped by default now, and the builder says so.
