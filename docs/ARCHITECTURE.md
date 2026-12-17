# PSSR architecture

Status: **host-tested and checked in Azahar; not yet measured on hardware.** Nothing here was measured
on a physical Old 3DS. Measurements: [BENCHMARK.md](BENCHMARK.md).

PSSR renders the 3D world into a smaller viewport of an offscreen texture and rebuilds the 240x400 top
screen from it in one GPU pass, before the HUD is drawn. Optionally, a dynamic resolution controller
(DRS) picks the scale from frame timings. There is no CPU pixel processing and no temporal history,
and it is not a port of FSR or DLSS: the pass is a vertex shader plus at most four TEV stages.

PSSR changes nothing in game logic, camera, projection, assets, HUD or text (always native), or the
bottom screen. With the upscaler off, the only GPU work it adds is the clear and bind of your own
target in `pssr_world_begin`.

## Source layout

| File | Builds on | Role |
|---|---|---|
| `include/pssr/pssr.h` | host + 3DS | public C API |
| `src/core.h`, `src/config.cpp` | host + 3DS | profiles, viewport, reconstruction mapping, config parsing and sanitising |
| `src/drs.{h,cpp}` | host + 3DS | DRS controller (no allocation, fixed sample rings) |
| `src/target.{h,cpp}` | 3DS | offscreen framebuffer (own or shared), clear-value packing |
| `src/pass.{h,cpp}` | 3DS | `ReconstructionPass`, the TEV programs |
| `src/pssr.cpp` | 3DS | frame API, configuration changes, scale choice, telemetry |
| `shaders/pssr_reconstruct.v.pica` | 3DS | reconstruction vertex shader (412 bytes assembled) |
| `tests/` | host | mock citro3d, reference TEV model, test suites, synthetic benchmark |

The host tests compile the 3DS files too, against `tests/mock/citro3d.h`, a call-recording mock.

## Frame flow

```
C3D_FrameBegin                 waits for the previous frame's GPU work
pssr_frame_begin(flags)
  apply a pending pssr_set_config (allocate / release the target here: the GPU is idle)
  choose the scale: fixed | DRS | development cycle; native with PSSR_FRAME_NATIVE
pssr_world_begin(native_target, clear, depth)
  scaled -> split, clear the offscreen target, bind it, viewport (0, 0, w, h)
  native -> clear and bind native_target (unchanged path)
  ... world draws (same projection, same culling, same draw list) ...
pssr_world_end(display)        (or pssr_resolve_begin + pssr_resolve_draw)
  scaled -> split, bind display (full viewport), one C3D_DrawElements (18 triangles)
  native -> nothing
HUD, text: drawn afterwards on the display at native resolution
C3D_FrameEnd
pssr_observe(timing)           DRS input
```

The viewport shrinks at the same origin, so the projection matrix stays as it is: the scene simply
covers texels `[0,w) x [0,h)` of the tilted texture. Clip x follows texture u (the 240-pixel axis,
screen vertical), and clip y follows texture v (the 400-pixel axis, screen horizontal).

**Clear ordering.** A citro3d clear is a GX memory fill that enters the GPU queue immediately. Draws,
by contrast, wait in the command buffer until the next `C3D_FrameSplit`. `pssr_world_begin` therefore
splits before clearing the offscreen target. Otherwise, in stereo, the right eye's clear would run
before the left eye's reconstruction, which still samples that texture.

**Why a plain framebuffer.** The offscreen target is a `C3D_FrameBuf` over a VRAM texture and a VRAM
depth buffer, not a `C3D_RenderTarget`. citro3d 1.7.1 stops the program (`svcBreak`) if a render
target is deleted inside a frame. PSSR releases its target at `pssr_frame_begin`, inside the frame,
once the GPU is idle.

## Resolution profiles

| Profile | Scale | Screen (w x h) | Tilted viewport (w x h) | Pixels |
|---|---|---|---|---|
| Native | 1.0 | 400x240 | 240x400 | 100 % |
| Ultra Quality | 0.9 | 360x216 | 216x360 | 81 % |
| Quality | 0.8 | 320x192 | 192x320 | 64 % |
| Balanced | 0.7 | 280x168 | 168x280 | 49 % |
| Performance | 0.6 | 240x144 | 144x240 | 36 % |
| Ultra Performance | 0.5 | 200x120 | 120x200 | 25 % |

For a scale `s`, the screen width is `round(400 s)` and the height `(width*3+2)/5`, so every scale
keeps 5:3.

## Reconstruction mapping

Output pixel centre `x` (0.5 .. N-0.5, N = 240 or 400) samples source texel coordinate

```
s(x) = 0.5 + e + (x - 0.5) * (n - 1 - 2e) / (N - 1),     e = 1/32 texel
```

so the first and last output pixels land on the first and last source texel centres (centre-aligned,
no half-texel shift, no edge bleed). The inset `e` keeps every bilinear footprint inside the rendered
region despite the 8-bit fractional interpolation. The vertex shader receives this as `tcm` (offset
and slope per axis).

## Vertex shader and the 4x4 grid

PicaSharpen samples two extra taps one source texel away (`tc0 -/+ tap`). The taps must be whole
texels: a half-texel tap lands between bilinear knots and produces a periodic modulation on flat
gradients (verified in the host reference). At the edges, a one-texel tap would read outside the
rendered region (the clear colour or stale texels), and texture reads have no scissor.

So the pass draws a 4x4 vertex grid: 9 quads, 18 triangles, 54 u8 indices, one `C3D_DrawElements`.
The vertex attribute is `v0 = (side_u, side_v, inner_u, inner_v)`. The inner lines sit where a full
tap first fits. Between the edge and the inner line, the tap mask ramps linearly from `geo.zw` (the
share of a tap that fits at the edge) to 1. The vertex interpolator does the ramp, so the outward
tap stays exactly on the edge texel centre and no tap leaves the region (`outside_reads = 0` in every
host test and synthetic run).

## TEV programs

Nearest and Bilinear: stage 0 copies texture 0 (alpha 1); stages 1-5 pass through.

PicaSharpen: texture units 0, 1 and 2 all sample the scene through a LINEAR view, unit 0 at `tc0`,
unit 1 at `tc1 = tc0 - tap` and unit 2 at `tc2 = tc0 + tap`. Stages (RGB; alpha is constant 1):

| Stage | Sources | Operands | Function | Result |
|---|---|---|---|---|
| 0 | TEX1, TEX2, CONST(0x80) | colour | INTERPOLATE | `B = (T1 + T2) / 2` (blur) |
| 1 | PREV, TEX0, CONST(k) | colour | INTERPOLATE | `M = B*k + C*(1-k)` |
| 2 | PREV, TEX0 | colour, 1-colour | ADD_SIGNED | `D = M + (1 - C) - 0.5 = 0.5 - k(C - B)` |
| 3 | TEX0, PREV | colour, 1-colour | ADD_SIGNED | `R = C + (1 - D) - 0.5 = C + k(C - B)` |
| 4, 5 | - | - | REPLACE PREV | pass-through (free for the caller) |

`R = C + k (C - B)` is an unsharp mask whose blur `B` comes from two taps. Stage 2 stores the
difference around 0.5, and the stage output clamps it to [0, 1]. That clamp never changes the result:
it only applies when `|k(C-B)| > 0.5`. Then `|C - B| > 0.5` forces `C > 0.5` (or `C < 0.5`), the true
result lies above 1 (or below 0), and the clamped path `C +/- 0.5` saturates to the same 1 (or 0).

`sharpen_axis` picks the tap direction in screen terms: `diagonal` (the default; both offsets
non-zero), `horizontal` or `vertical`. With two taps, the diagonal kernel reaches detail along both
screen axes.

The combiner buffer (`GPU_PREVIOUS_BUFFER`) is deliberately not used: its one-stage delay is a known
source of differences between emulators and hardware.

The default strength, `sharpness = 0.20`, is the host synthetic optimum for the diagonal kernel
([BENCHMARK.md](BENCHMARK.md)). A strength of 0.35 already scores worse than plain Bilinear on the
band-limited scene at every profile.

### Arithmetic models and the flat-area tie

The host reference (`tests/reference.h`) evaluates the configured TEV state in two models:

- **Integer** (bias 128 for ADD_SIGNED, 8-bit operands): flat areas (`C = B`) come out exact.
- **Float** (bias 0.5, as Azahar's shader generator does): `D = 0.5` lands on code 127.5, so the
  round-trip can move a flat area by one code.

The maximum error against the ideal `C + k(C-B)` over k = 0..1 is 1.87 codes in the float model and
1.75 codes in the integer model (the test bound is 2.5). **Not yet checked on hardware:** which rounding the PICA200 uses for ADD_SIGNED
with these operands. A one-code error on flat areas is invisible, but it would show up in a bit-exact
comparison.

## TEV stage budget and caller colour passes

The PICA200 has six TEV stages. `pssr_resolve_begin(display, reserved)` sets up the pass and returns
the first stage the caller may use: 1 for Nearest and Bilinear, 4 for PicaSharpen. The caller's
stages read `GPU_PREVIOUS`. When PicaSharpen would leave fewer than `reserved` stages free, the pass
draws Bilinear instead and counts `sharpen_fallbacks`.

Options not implemented: a second pass (sharpen into a second texture, then grade; it costs 512 KiB
of VRAM and one more full-screen pass), or folding the colour curve into the world shaders.

## Dynamic resolution (DRS)

Inputs per frame (`PssrFrameTiming`):

- `gpu_ms` = `C3D_GetDrawingTime()`, the GPU time of a frame that ended one or two frames ago;
- `cpu_ms` = `frame_ms - wait_ms`, the frame time without the vsync/GPU wait;
- `representative` = false for loading, streaming stalls, menus and video. Steady CPU work (an
  overlay drawn every frame) belongs in `cpu_ms`; do not exclude it, or DRS runs out of samples.

The controller (`DynamicResolution::observe`) works on a ladder of levels: `max`, every profile
strictly between, then `min`.

1. **Filter.** Ignore non-representative, non-finite and `gpu <= 0` frames, and frames longer than
   four budgets (hitches). Also ignore `settle_frames` (3) after every switch, because the GPU time
   still belongs to the old scale.
2. **Sample.** Keep `gpu` and `cpu` in 1024-sample rings. The bottleneck is the GPU if the 8-frame
   GPU median is at least the CPU median, otherwise the CPU; it is `none` when both are below the
   upscale threshold.
3. **Cooldown.** No decision during `switch_cooldown_frames` (60) after a switch.
4. **Down.** Lower the level when the GPU median over `downscale_window_frames` (8) is above
   `downscale_threshold_ms` (32) **and** the frame is GPU-bound. Go down one level, or two if the
   median is above 1.25x the threshold. A CPU-bound frame never lowers the resolution.
5. **Up.** Raise one level once there are `upscale_window_frames` (120) samples, the GPU p90 is below
   `upscale_threshold_ms` (25), and the predicted p90 at the next level,
   `p90 * (1 + fill * (r^2 - 1))`, is at most `gpu_target_ms` (30). Here `fill = 0.75` is the
   assumed share of GPU time that scales with pixels, and `r` is the scale ratio.
6. **Ping-pong back-off.** A downscale within 10 s of an upscale doubles the upscale window (up to
   x4). Every stable minute halves it again.

These are starting values for a 30 FPS target. Tune them by measuring on hardware.

## Native bypass

| Config | Native frames | Scaled frames |
|---|---|---|
| upscaler off or resolution native (default) | your target, cleared and bound | - |
| on, own target | your target, unchanged | PSSR target at (w,h) + reconstruction |
| on, shared target | your target (often the shared one), your own resolve | shared target at (w,h) + reconstruction |

At scale 1.0 (DRS at its top level, or the cycle's Native step), no reconstruction pass runs.

## Fallbacks

- **Target or shader initialisation fails, or VRAM is short:** scaling stays off (native
  rendering). `error` says why and `fallback_events` counts it. Optional compact formats
  (RGB565 + D16) halve the VRAM cost.
- **A shared target is not 256x512 or has no depth buffer:** it is rejected and PSSR never scales.
- **PicaSharpen while the caller reserves more than two TEV stages:** the pass draws Bilinear and
  counts `sharpen_fallbacks`.
- **A world begun but never resolved:** it is dropped at the next `pssr_frame_begin`.

## Edge-aware reconstruction (research, not implemented)

An edge-aware variant would lower the sharpening strength where local contrast is high (less
overshoot on hard edges) and raise it on fine texture. The TEV has no min/max, abs, comparison or
per-pixel branching. A contrast-adaptive weight needs `|luma(C - B)|`, which costs:

- two SUBTRACT stages (clamped differences in both directions);
- a DOT3 or scale stage for luma;
- a stage that turns the contrast into an INTERPOLATE weight.

Together with the four sharpen stages, that exceeds the six available, or needs the combiner buffer.

The host synthetic measured its best case in double precision (`adaptive_metrics.csv`,
`k_eff = k_max * max(0, 1 - gain * |luma(C - B)|)`). On the band-limited scene, no adaptive setting
beat the fixed `k = 0.20`. On the test card, the best adaptive setting gained 0.1–0.2 dB. That does
not justify spending two or more TEV stages.

## Verification

- **Host:** `pssr_tests` covers profiles, config, mapping, DRS scenarios, pass call contracts, TEV
  arithmetic and outside reads. `pssr_api_tests` covers the frame flow, runtime switching, VRAM
  guards, shared targets, stereo ordering and DRS through the API. `pssr_synthetic` produces PSNR
  per tile and PPM output.
- **Azahar:** the example boots and switches modes; see [BENCHMARK.md](BENCHMARK.md).
- **Physical console:** not run.
