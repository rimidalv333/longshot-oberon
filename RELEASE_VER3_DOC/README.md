# RELEASE_VER3_DOC

What went into Longshot Oberon 3.0.0, how, and what we learned. It lives in the repository only: it isn't part of the
release zip and nothing in it is needed to build or play.

Start with **[FINDINGS-3.0.0.md](FINDINGS-3.0.0.md)** (one page), then **[10-all-changes-since-2.0.md](10-all-changes-since-2.0.md)**
for the full list.

| File | What | Kind |
|---|---|---|
| [02-r2-prompt-hud-tracking.md](02-r2-prompt-hud-tracking.md) | The R2 / Shoot Arrow prompt shuddering (HB7 + HB8) | Frame generation, HUD |
| [03-ghost-souls-and-glowing-effects.md](03-ghost-souls-and-glowing-effects.md) | ghost souls and glows ghosting; the effects mask (FX1, off) | Frame generation, experimental |
| [04-crawlspace-fg-experiments.md](04-crawlspace-fg-experiments.md) | Crawlspace smear: what was tried and reverted | Frame generation |
| [05-motion-blur.md](05-motion-blur.md) | Motion blur for the raw 30 (MB1) | Picture |
| [06-how-fg-sees-motion.md](06-how-fg-sees-motion.md) | How the motion frame generation uses is made, with the hero's | Reference |
| [07-lowlat-default.md](07-lowlat-default.md) | Low latency pacing on in the code (LL1D) | Frame generation |
| [08-builder-profiles-docs.md](08-builder-profiles-docs.md) | Builder (hash check, the end warning), profiles, README | Builder |
| [09-env-switches-for-hitches.md](09-env-switches-for-hitches.md) | The switches for CPU and hitching, and their costs | Settings |
| [10-all-changes-since-2.0.md](10-all-changes-since-2.0.md) | Every change since 2.0.0, by kind | Index |
| [devlog/](devlog/) | The working notes (the phase 1 log and the audit), unedited | Reference |
