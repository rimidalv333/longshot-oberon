# Motion blur for the raw 30 (MB1, `RX_VK_MBLUR`)

**What:** the roadmap's "smoothed 30": every frame shown is one the game drew, and a camera-shutter blur fills the 33 ms
step of a pan, so a locked 30 doesn't stutter in motion. It's the fallback for anyone who doesn't want frame generation's
artifacts. It still feels like 30, and it can't hide hitches (a late frame is still late).

**How** (`gpu/vk/vk_temporal.cpp` `mblur_apply`, `gpu/vk/shaders/mblur.comp`):
- runs on the upscaler's picture before the HUD (so text and icons stay sharp), before the sharpening pass;
- each pixel is smeared along its own motion (the camera's and the actors': the same motion FSR uses), times the shutter
  (`RX_VK_MBLUR` percent of a frame: 15 light, 50 a film camera's), capped at `RX_VK_MBLUR_MAX` px (48);
- `RX_VK_MBLUR_SAMPLES` taps (12) along the motion, dithered, weighted by depth like McGuire et al. 2012: a running hero
  smears over the background, the background never smears into him, a still hero stays sharp while the world pans;
- a pixel moving under half a pixel is left exactly as it was; no blur on camera cuts or resets.

**Safety:** off while frame generation makes frames (it would blur what FSR interpolates; `RX_VK_MBLUR_FG=1` forces it).
Its one 16.6 MB picture (1080p) is made only while 64 MB over the game's reserve is free. Estimated 0.3–0.6 ms GPU.
Every profile carries `RX_VK_MBLUR=15`: it does nothing on the frame generation ones.
