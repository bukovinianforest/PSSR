# Retail games: research notes (nothing implemented)

PSSR is a library: a game links it and calls it around its world rendering. This note looks at
whether the same idea could reach commercial 3DS games that cannot be rebuilt. It is a feasibility
sketch only. There is no code for it in this repository, and none is planned.

## Why there is no global switch

A PC handheld can upscale any game because a compositor (gamescope on the Steam Deck) owns the final
image and tells the game what size to render at. On the 3DS:

- each game builds its own GPU command lists and submits them through the GSP service;
- the colour and depth buffer addresses, their sizes and the viewport are plain register writes
  inside those lists;
- the finished top-screen buffer goes to the LCD through a display transfer that the game also
  issues.

No system layer chooses the render size. Scaling the transferred image afterwards costs extra work
and saves none: every world pixel has already been drawn at full size.

## What per-game patching would need

A plugin loaded into the game process (for example through the Luma3DS plugin loader, `.3gx`) could
intercept command-list submission and rewrite the lists before the GPU sees them:

1. **Find the world pass.** Identify which colour/depth buffer pair holds the 3D world, and which
   draws are UI, shadow maps, reflections or other render-to-texture passes that must stay as they
   are. This differs per game, and often per scene.
2. **Shrink it.** Point the world pass at a larger, padded offscreen buffer, or reuse the game's
   own buffer, and reduce the viewport registers (and any scissor) by the chosen scale. Leave the
   projection as it is.
3. **Rebuild it.** Insert a reconstruction draw (PSSR's grid, shader and TEV program) after the last
   world draw and before the first UI draw. Save and restore every register the inserted draw
   changes.
4. **Keep the rest consistent.** Depth buffers that the game reads back or reuses, post-processing
   passes that sample the world buffer, and display transfers that assume a size would all need
   adjusting.

## Costs and risks

- **CPU:** parsing and rewriting every command list on the 268 MHz ARM11 costs CPU time. Many
  demanding games are already CPU-bound, and those gain nothing from fewer pixels.
- **Fragility:** a rule that finds "the world pass" in one game does not carry over to another.
  Every title needs its own reverse engineering and testing.
- **Correctness:** missing one dependent pass produces corrupted frames rather than a slower game.
- **Legal and ethical limits:** patches must not contain or distribute any game code or data.
  Analysis must stay within what the owner of a legally obtained copy may do.

## Conclusion

It may be possible for an individual game as a research project. It is not a general product, and
it is out of scope here. For homebrew, linking PSSR is simpler, safe and portable.
