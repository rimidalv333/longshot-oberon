[RELEASE_VER3_DOC](README.md) · Longshot Oberon 3.0.0

# Crawlspace judder under frame generation (experiments, reverted)

## What was seen

Proning through a crawlspace and out into the room: the camera judders and smears on made frames. Partly fixed before (FI_NEAR_GUARD + FI_OF_GUARD, in 3.0: the faded hero right at the camera still writes depth, which feeds FSR 3.1 huge wrong motion; the guards demote it and take the optical flow's colour where the game's motion is broken).

## What was tried

- **FI_OF_NEAR**: the optical-flow guard only for near-camera motion (its blocks lock onto the wrong repeat on detailed far geometry).
- **FI_OF_SHIFT**: the guard back on far motion only where a 1 px shift doesn't fix the game's sample (for the ghost soul).

Both were reverted at my request before shipping; the 2.x guards stay as they were. They're kept here because the reasoning is still right: the remaining smear is the guard taking blocky optical-flow colour on detailed far geometry, and fixing it means telling "right motion with edge shimmer" from "wrong motion" per pixel, which can't be done blind. Backups: `_port1125b/before_fion`, `before_poe`.
