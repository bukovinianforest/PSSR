# PSSR: Pica Super Scaled Resolution

Reduced-resolution 3D rendering for Nintendo 3DS homebrew built on citro3d. The game draws its 3D
world into a smaller viewport of an offscreen target. PSSR then rebuilds the 400x240 top-screen image
on the GPU, before the HUD is drawn, so text and UI stay at native resolution. A dynamic resolution
controller (DRS) can choose the scale for you from frame timings.

- **Three reconstruction filters:** Nearest, Bilinear and PicaSharpen (bilinear plus a two-tap
  unsharp mask in 4 of the PICA200's 6 TEV stages).
- **Six profiles,** from Native (1.0) to Ultra Performance (0.5), or any scale in between. The image
  is always 5:3.
- **Dynamic resolution** that only lowers the scale when the GPU is the bottleneck: fewer pixels do
  not help a CPU-bound frame. It also uses hysteresis and backs off when it starts to ping-pong.
- **Fixed per-frame cost:** one draw call (18 triangles). No allocation per frame, no CPU pixel work,
  no readback, no exceptions or RTTI.
- **C API** (`include/pssr/pssr.h`) for both C and C++ games. The library itself needs no C++ runtime.

## Filters

The same frame of the example scene, rendered at 70 % (280x168) and shown at 6x zoom. The white
crosshair is HUD: it is drawn after the reconstruction, so it stays sharp with every filter.

![Native, Nearest, Bilinear and PicaSharpen at 70 %](docs/images/filters_70_zoom.png)

| Filter | Look | TEV stages |
|---|---|---|
| Nearest | hard pixels, uneven edges | 1 |
| Bilinear | smooth, a bit soft | 1 |
| PicaSharpen | Bilinear with crisper edges; slight halos on hard edges | 4 |

[The same comparison at 50 % (200x120)](docs/images/filters_50_zoom.png). All pictures are framebuffer
captures from the Azahar emulator, not from a console.

## Why it is not a "Steam Deck" style global scaler

On a Steam Deck, gamescope can upscale any game because it is a compositor: it sits between the game
and the display and decides what size the game renders at. The 3DS has no such layer. A game renders
straight into GSP framebuffers at a size it picks itself. An add-on that only rescales the finished
frame gains nothing, because the GPU has already paid for every pixel.

The speed-up has to come from the game rendering its world with fewer pixels. So PSSR is a library
that a game links in, with a few calls around its world rendering. For retail games, see
[docs/RETAIL_RESEARCH.md](docs/RETAIL_RESEARCH.md): research notes only, nothing is implemented.

## Integration (about 10 lines)

```c
#include <pssr/pssr.h>

// after C3D_Init and creating your top-screen target `top` (240x400, as usual):
PssrConfig cfg;
pssr_config_default(&cfg);
cfg.upscaler = PSSR_UPSCALER_BILINEAR;
cfg.resolution = PSSR_RESOLUTION_DYNAMIC;      // or FIXED with cfg.render_scale = 0.8f
pssr_init(NULL, &cfg);                         // allocates 1 MiB of VRAM (see Memory)

// every frame:
C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
pssr_frame_begin(0);                           // applies pssr_set_config, picks this frame's scale
pssr_world_begin(top, 0x203048FF, 0);          // clears and binds the world target
draw_world();                                  // unchanged: same projection, same draws
pssr_world_end(top);                           // reconstruction onto `top`
draw_hud();                                    // native; set your own GPU state again first
C3D_FrameEnd(0);

// once per frame, for dynamic resolution (see example/source/main.c):
PssrFrameTiming t = { frame_ms, frame_ms - wait_ms, C3D_GetDrawingTime(), true };
pssr_observe(&t);

// on exit, with the GPU idle:
pssr_exit();
```

A few things to know:

- **Inside the world,** do not call `C3D_FrameDrawOn` or `C3D_SetViewport`. If you use scissor
  rectangles, scale them by `pssr_world_viewport`.
- **After `pssr_world_end`,** PSSR has changed the shader program, attribute and buffer state,
  texture units 0-2, the TEV, depth and alpha test, blending, culling, fog and scissor. Set what
  your HUD needs again.
- **On scaled frames the display target is not cleared:** the reconstruction covers all of its
  colour. If your HUD tests depth, clear the display's depth yourself.
- **Stereo:** call `pssr_world_begin`/`pssr_world_end` once per eye. Both eyes use the same scale
  and share one offscreen target.
- **Menus, title screens and video:** pass `PSSR_FRAME_NATIVE` to `pssr_frame_begin` to draw that
  frame at native size.
- **Settings menu:** `pssr_set_config` can be called at any time. It takes effect at the next
  `pssr_frame_begin`, after `C3D_FrameBegin` has waited for the GPU. Turning PSSR off frees its VRAM
  there.
- **Config files:** `pssr_config_set(&cfg, key, value)` parses flat `key=value` settings
  (`upscaler`, `resolution`, `render_scale`, `sharpness`, `min_scale`, `max_scale`, `target_fps`,
  `drs_*`, ...).

### Advanced: an existing colour pass

If your game already draws into an offscreen target for post-processing, pass it as
`PssrInitInfo.shared_target` / `shared_color`. It must be a 256x512 texture with a depth buffer. PSSR
then draws scaled worlds into it and allocates no VRAM. To grade colours in the same draw, call
`pssr_resolve_begin(display, reserved_stages)` instead of `pssr_world_end`. It returns the first free
TEV stage (1, or 4 with sharpening). Configure your stages from there with `GPU_PREVIOUS` as input,
then call `pssr_resolve_draw()`. If PicaSharpen would leave fewer than `reserved_stages` free, the
pass falls back to Bilinear and counts it in `sharpen_fallbacks`.

Two stages are enough for simple grading on top of PicaSharpen. This one is contrast, as a black
level plus gain:

```c
int s = pssr_resolve_begin(top, 2);            // instead of pssr_world_end(top)
if (s >= 0) {                                  // -1 on a native frame: nothing to resolve
    C3D_TexEnv* e = C3D_GetTexEnv(s);          // previous - 0.10
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, 0);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_SUBTRACT);
    C3D_TexEnvColor(e, 0xFF1A1A1A);
    e = C3D_GetTexEnv(s + 1);                  // x 1.25 (0.627 x 2)
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, 0);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
    C3D_TexEnvColor(e, 0xFFA0A0A0);
    C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_2);
    pssr_resolve_draw();
}
```

Another pair that fits is a brightening curve, `x(2 - x)`, as `GPU_INTERPOLATE` of (white, previous,
previous), and a cheap desaturation that interpolates towards the green channel
(`GPU_TEVOP_RGB_SRC_G`). A filmic tone mapper does not fit in two stages. Native frames skip the
resolve, so apply the same grading there yourself if the look has to match.

![PicaSharpen alone, with a curve and desaturation, and with contrast](docs/images/sharpen_colour.png)

## Memory

| Resource | Size | Where |
|---|---|---|
| Offscreen colour, 256x512 RGBA8 (or RGB565) | 512 KiB (256 KiB) | VRAM, only while scaling is enabled |
| Offscreen depth, 256x512 D24S8 (or D24 / D16) | 512 KiB (384 / 256 KiB) | VRAM, only while scaling is enabled |
| Reconstruction grid (16 vertices, 54 indices) + 8x8 dummy texture | < 1 KiB | linear heap |
| Shader program | about 0.5 KiB | heap |
| DRS sample rings | 12 KiB | static (BSS) |

The target is the same size at every scale, so changing the scale never allocates. With a shared
target, PSSR uses no VRAM at all. Allocation is refused if the target does not fit, or if it would
leave less than `PssrInitInfo.vram_reserve` bytes free. The game then keeps rendering natively and
`pssr_get_telemetry()->error` says why. With `compact_fallback` set, PSSR first tries RGB565 + D16
(512 KiB).

## Limits

- Top screen only, 400x240. The 800-pixel wide mode is not supported. Stereo works.
- Reconstruction is spatial only. Thin lines and pixel detail lost at a lower scale do not come back,
  and there is no temporal accumulation.
- PicaSharpen uses 4 TEV stages. When your colour pass needs more than 2, the pass falls back to
  Bilinear.
- The offscreen target is cleared in full every frame, whatever the scale.
- A lower scale only helps GPU-bound frames. DRS detects CPU-bound frames and keeps the scale.

## Emulator vs hardware

**Azahar cannot show the speed-up.** Its simulated GPU timing does not depend on the pixel count:
the same frame reports the same GPU time from scale 1.0 down to 0.5. Use the emulator to check
correctness: that the build boots, renders, switches modes and frees its memory. Measure speed only
on a real console. No number in this repository is a measured Old 3DS gain. See
[docs/BENCHMARK.md](docs/BENCHMARK.md) for what was measured, and for a hardware test plan.

## Building

You need devkitPro with the `3ds-dev` packages (devkitARM, libctru, citro3d, picasso, bin2s).

```bash
export DEVKITPRO=/opt/devkitpro
make                 # lib/libpssr.a
make install         # into $DEVKITPRO/portlibs/3ds (PREFIX=... to change)
make example         # example/pssr_demo.3dsx
make test            # host tests (CMake, any C++17 compiler; no devkitPro needed)
```

Link with `-lpssr -lcitro3d -lctru -lm`. A C game can link with `gcc`: the library uses no exceptions,
RTTI or C++ runtime symbols.

## Example

`example/` is a small citro3d app: a field of rotating cubes over a checkerboard, a native HUD with
one-pixel lines, and the options on the bottom screen (D-pad or touch). It shows the upscaler,
resolution (Native, Dynamic, 90 % ... 50 %), sharpness and a "GPU load" setting. The GPU load adds
translucent full-screen layers so that dynamic resolution has something to react to on hardware.
The bottom screen also shows live telemetry.

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): frame flow, mapping, the TEV program, DRS and fallbacks.
- [docs/BENCHMARK.md](docs/BENCHMARK.md): quality measurements, emulator findings, hardware test plan.
- [docs/RETAIL_RESEARCH.md](docs/RETAIL_RESEARCH.md): why retail games would need per-game patching.

## Status

Version 0.1.0. Host-tested and checked in Azahar. **Not yet measured on a physical Old 3DS.**

## License

MIT, see [LICENSE](LICENSE).
