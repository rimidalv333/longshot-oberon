[RELEASE_VER3_DOC](README.md) · Longshot Oberon 3.0.0

# How frame generation sees motion (RX_VK_DLSS_DEBUG=motion)

The game has no motion vectors of its own. The temporal chain makes them: the camera's motion from the scene's depth, reprojected through the camera of the frame before (`dlss_prep.comp`), and then **actor motion** drawn over it: every skinned draw (the hero, NPCs, enemies, animals) and the held and moving props (rocks, pots, doors) drawn again, each vertex with this frame's bones and the frame before's (`dlss_actor.vert`), so their pixels get their own motion. FSR 3.1 upscaling and FSR 3.1 frame interpolation both read this.

`RX_VK_DLSS_DEBUG=motion` shows it instead of the picture: the sideways motion as red, the up-and-down motion as green (16 px and more: full), the depth as blue. These are crops of the hero from a recording of it (20261201_193715.webm):

|  |  |  |
|---|---|

the hero reads in his own colour against the background's: his body, cap, sleeves, legs and boots all moving with him (2.x fixed the limbs and hair that used to keep the background's motion: ACT1/ACT3/ACT4). What doesn't get its own motion: particles and glows (03), foliage moved in its vertex shader, water. That's why those are the parts of a made frame that can still go wrong.
