[RELEASE_VER3_DOC](README.md) · Longshot Oberon 3.0.0

# The "Fire/Shoot Arrow R2" prompt jumping on made frames (HB7 + HB8)

## What was seen

While aiming the bow or hookshot, the button prompt at the bottom middle (and its dark see-through band) shuddered 2–40 px left and right, sometimes up, on every made frame. Depends on the camera's movement and what's behind it.

## Why

Frame generation keeps the HUD out of the made frames and lays it over whole. Pieces of HUD that move between the game's frames (speech bubbles over NPCs, pickups) are tracked (`fg_hud_track.comp`) and drawn at the made frame's time between their two places. To track, the HUD is cut into 8 px cells and the cells are listed for the matching. That list held **2,047 cells**. The 3.0 HUD (hearts, item buttons, the map, the prompt's band) is bigger than that, and the prompt's letters were among the cells left out. Its moves were judged on its see-through band alone, and a see-through band shows the scene behind it, which moves: the tracker "found" the prompt moving and slid it.

The log that showed it (`RX_VK_FG_HUDTRACK_LOG=1`, new for this):

```
vk: hud track: piece 3 at (840,968) px, 396 cells, 473 samples, staying misfit 0.037, bright 0 (one frame only 0), moved by (-15,3) (HB_LOG)
```

396 cells but only 473 samples looked at, and not one of the letters' bright pixels.

## The fix

- **HB8**: the list is 8,191 cells (the table 8,192 wide), so every piece is judged on all of its pixels.
- **HB7**: a piece whose bright, solid part (letters, a button's plate: HUD pixels with the brightest channel over 0.75) is in the same place in both frames is standing still, and is never moved, whatever its see-through parts do. A moving speech bubble takes its white plate and text with it, so it's tracked as before.

Tested on the console: the prompt stays still, NPC speech bubbles still glide. Off: `RX_VK_FG_HUDTRACK_EDGE=0` (HB7). `RX_VK_FG_HUDTRACK=0` turns all tracking off (the prompt is fine then, but bubbles step at 30).

## Getting there

Two earlier tries judged "still" by measures the missing cells made blind (an HB6 see-through fit, and a first HB7 that looked for letters 0.25 over the scene). Neither could work without the letters in the list. Lesson: add the measurement first (HB_LOG), then fix.

Files: `gpu/vk/shaders/fg_hud_track.comp` (+ header), `gpu/vk/vk_framegen.cpp`.
