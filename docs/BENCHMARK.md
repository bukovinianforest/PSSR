# PSSR benchmark

Status: **host- and Azahar-checked; not yet measured on hardware.** No number in this document comes
from a physical Old 3DS, and none of them is a claim about Old 3DS performance. Design:
[ARCHITECTURE.md](ARCHITECTURE.md).

## 1. Host: reconstruction quality (synthetic scenes)

Tool: `tests/synthetic.cpp`. Run it with `make test` and then
`build-host/pssr_synthetic <output dir>`. For every profile, it:

1. renders the scene directly at the reduced size (analytic, so there is no aliasing from a resample);
2. runs the real pass setup through the mock citro3d;
3. evaluates the configured TEV state with the host reference (float model).

PSNR is measured against the same scene evaluated at native 400x240.

Scenes:

- **Analytic test card,** 8 tiles: gradients, 1-pixel lines, checkers (1/2/4/8 px), edges and a disc,
  a zone plate, a dot grid, bars, chroma stripes. It is adversarial on purpose: detail above the
  reduced Nyquist limit cannot be reconstructed by any spatial upscaler.
- **Band-limited scene:** 48 random sinusoids up to 0.22 cycles per pixel, a stand-in for textured
  surfaces seen at a distance.

PSNR (dB), band-limited scene:

| Profile | Nearest | Bilinear | PicaSharpen k=0.15 | **k=0.20** | k=0.35 | k=0.20 vertical | k=0.20 horizontal |
|---|---|---|---|---|---|---|---|
| Ultra Quality 0.9 | 29.12 | 37.83 | 40.07 | **39.76** | 36.53 | 39.98 | 39.40 |
| Quality 0.8 | 27.99 | 35.19 | 36.89 | **36.72** | 34.30 | 36.83 | 36.43 |
| Balanced 0.7 | 26.66 | 32.48 | 33.78 | **33.71** | 31.99 | 33.74 | 33.46 |
| Performance 0.6 | 25.02 | 29.74 | 30.70 | **30.67** | 29.49 | 30.69 | 30.49 |
| Ultra Performance 0.5 | 24.09 | 26.85 | 27.41 | **27.37** | 26.57 | 27.42 | 27.32 |

PSNR (dB), analytic test card (all 8 tiles):

| Profile | Nearest | Bilinear | PicaSharpen k=0.15 | **k=0.20** | k=0.35 |
|---|---|---|---|---|---|
| Ultra Quality 0.9 | 17.06 | 16.94 | 17.05 | **17.02** | 16.81 |
| Quality 0.8 | 14.80 | 15.76 | 15.73 | **15.66** | 15.39 |
| Balanced 0.7 | 13.34 | 14.68 | 14.54 | **14.44** | 14.15 |
| Performance 0.6 | 12.13 | 13.66 | 13.52 | **13.43** | 13.13 |
| Ultra Performance 0.5 | 13.15 | 13.34 | 13.39 | **13.37** | 13.23 |

`synthetic_metrics.csv` holds every variant (5 profiles x 16 variants): per-tile PSNR and the count of
texel reads outside the rendered region, which is 0 everywhere.

Findings:

- On the band-limited scene, PicaSharpen with the diagonal kernel beats Bilinear by 0.5–1.9 dB at
  k = 0.20 (up to 2.2 dB at k = 0.15) at every profile. The optimum is k = 0.15–0.20; the default is
  0.20.
- At k = 0.35, PicaSharpen is already below Bilinear at every profile on the band-limited scene.
- On the analytic card, no upscaler recovers 1-pixel lines or fine checkers. All modes stay at
  13–17 dB, PicaSharpen at k = 0.20 is within 0.25 dB of Bilinear, and stronger sharpening only adds
  ringing.
- Nearest is far below Bilinear everywhere except the flat gradient tile.
- A contrast-adaptive weight, computed in ideal arithmetic, gave no gain over the fixed k = 0.20 on
  the band-limited scene and +0.1–0.2 dB on the card (`adaptive_metrics.csv`). It is not implemented.

## 2. Host: arithmetic of the TEV program

`pssr_tests` evaluates the configured combiner state for k = 0..1 against the ideal `C + k(C - B)`:

- maximum error 1.87 codes in the float model and 1.75 codes in the integer model;
- flat areas exact in the integer model, within one code in the float model.

## 3. Emulator findings (Azahar)

These come from integrating the same pass into a full 3D homebrew game and running it in Azahar
(Old 3DS mode, GPU timing simulation on, CPU clock reduced to approximate a console):

- **GPU time does not follow the pixel count.** At still camera positions, the emulated GPU time was
  identical (to 0.01 ms) at every scale from 1.0 down to 0.5. Azahar models per-command or per-vertex
  cost, not per-pixel fill, so **no emulator run can show what a lower resolution saves**.
- **The pass costs about 0.1 ms of CPU submit time** per eye. Its GPU cost (one full-screen grid with
  one or three texture fetches per pixel) is not modelled either.
- **With the upscaler off,** frame times and the captured top screen were identical to a build
  without the library.
- **On real game frames,** PicaSharpen at k = 0.20 scored 0.3–0.7 dB *below* Bilinear against the
  native frame. The host advantage on band-limited scenes does not carry over: native game frames
  carry pixel-level aliasing that no spatial reconstruction recovers. PSNR is not a perceptual score
  (the sharpened crops look slightly crisper). Still, **Bilinear is the safer default** until the
  result has been checked on the LCD.
- **Azahar's combiner returned flat areas one code darker** after PicaSharpen. That matches the float
  model; which rounding the PICA200 uses is an open hardware question.
- **DRS correctly kept native resolution on CPU-bound scenes.** It stepped down and back up only where
  the GPU was the bottleneck. With thresholds forced below the measured GPU time, it walked down one
  level per cooldown to the minimum, with no ping-pong.

The example app in this repository (`example/`) was checked in Azahar (Old 3DS mode). It boots,
renders the scaled world with a native HUD, and switches at runtime through these settings:

1. Bilinear 0.8
2. PicaSharpen (4 TEV stages)
3. Off (VRAM back to 0)
4. Nearest 0.5 (200x120)
5. Native
6. Dynamic
7. Off
8. Bilinear 0.7

It then exits with no emulator exception.

## 4. Hardware test plan (not run)

What only a console can answer:

1. **Fill scaling:** does `C3D_GetDrawingTime` fall with the world area, and by how much? This is
   what `drs_fill_fraction` should be.
2. **Pass cost:** what does the reconstruction cost on the GPU (one full-screen pass, 1 or 3 texture
   fetches per pixel)?
3. **Rounding:** does ADD_SIGNED keep flat areas exact, or one code off?
4. **Visual quality:** how does it look on the LCD, including stereo?

Suggested procedure with the example app:

1. Set "GPU load" until the frame is clearly GPU-bound at Native (GPU close to or above 33 ms).
2. For each resolution, Native, 90 % ... 50 %, wait a few seconds and note the GPU and frame times
   from the bottom screen.
3. Repeat with each upscaler.
4. Switch to Dynamic and check that the world size settles where the GPU time drops under the
   threshold.
5. Check that the HUD lines stay sharp at every scale.

For automated runs, `cycle_frames` steps through every profile without input.
