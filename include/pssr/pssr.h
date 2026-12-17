/*
 * PSSR - Pica Scaled Resolution
 *
 * Reduced-resolution world rendering for citro3d games on the Nintendo 3DS (PICA200): the 3D world is
 * drawn into a smaller viewport of an offscreen target and rebuilt at 400x240 on the GPU before the HUD,
 * so text and UI stay native. Optional dynamic resolution (DRS) picks the scale from frame timings.
 *
 * Frame flow (top screen, one eye; repeat world_begin/world_end per eye in stereo):
 *
 *     C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
 *     pssr_frame_begin(0);                         // applies pssr_set_config, picks this frame's scale
 *     pssr_world_begin(top, clear_color, 0);       // binds the reduced offscreen target, or `top`
 *     draw_world();                                // same projection, same draws as before
 *     pssr_world_end(top);                         // reconstruct onto `top` (scaled frames only)
 *     draw_hud();                                  // native resolution; set your own GPU state again
 *     C3D_FrameEnd(0);
 *     pssr_observe(&timing);                       // optional: DRS input
 *
 * No allocation per frame, no exceptions, no CPU pixel work. All functions are no-ops (native
 * rendering) when PSSR is off, not initialised, or out of VRAM.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <citro3d.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PSSR_VERSION_MAJOR 0
#define PSSR_VERSION_MINOR 1
#define PSSR_VERSION_PATCH 0
#define PSSR_VERSION_STRING "0.1.0"

/* Top screen, screen orientation. The GPU target is tilted (240 wide, 400 high). */
#define PSSR_SCREEN_WIDTH 400
#define PSSR_SCREEN_HEIGHT 240
/* Offscreen target texture (tilted, power-of-two padded). A shared target must have this size. */
#define PSSR_TARGET_TEX_WIDTH 256
#define PSSR_TARGET_TEX_HEIGHT 512

/* Every enum ends in a *_MAX_ENUM value: it keeps the enums int-sized in every compiler setting, so
 * the structs below have one layout for C and C++ callers. Not a valid setting. */

/* Reconstruction filter. OFF renders the world natively. */
typedef enum PssrUpscaler {
    PSSR_UPSCALER_OFF = 0,
    PSSR_UPSCALER_NEAREST,
    PSSR_UPSCALER_BILINEAR,
    PSSR_UPSCALER_SHARPEN, /* "PicaSharpen": bilinear + a 2-tap unsharp mask, 4 TEV stages */
    PSSR_UPSCALER_MAX_ENUM = 0x7FFFFFFF,
} PssrUpscaler;

typedef enum PssrResolution {
    PSSR_RESOLUTION_NATIVE = 0, /* scaling off, whatever the upscaler */
    PSSR_RESOLUTION_FIXED,      /* PssrConfig.render_scale */
    PSSR_RESOLUTION_DYNAMIC,    /* DRS between min_scale and max_scale */
    PSSR_RESOLUTION_MAX_ENUM = 0x7FFFFFFF,
} PssrResolution;

/* Direction of the two sharpening taps, in screen terms. */
typedef enum PssrSharpenAxis {
    PSSR_AXIS_HORIZONTAL = 0,
    PSSR_AXIS_VERTICAL,
    PSSR_AXIS_DIAGONAL,
    PSSR_AXIS_MAX_ENUM = 0x7FFFFFFF,
} PssrSharpenAxis;

typedef enum PssrBottleneck {
    PSSR_BOTTLENECK_UNKNOWN = 0,
    PSSR_BOTTLENECK_NONE, /* both GPU and CPU below the upscale threshold */
    PSSR_BOTTLENECK_GPU,
    PSSR_BOTTLENECK_CPU,
    PSSR_BOTTLENECK_MAX_ENUM = 0x7FFFFFFF,
} PssrBottleneck;

typedef enum PssrReason {
    PSSR_REASON_NONE = 0,
    PSSR_REASON_GPU_OVER_BUDGET,
    PSSR_REASON_GPU_HEADROOM,
    PSSR_REASON_CYCLE,
    PSSR_REASON_FIXED,
    PSSR_REASON_MAX_ENUM = 0x7FFFFFFF,
} PssrReason;

/* Dynamic resolution controller parameters. Defaults target 30 FPS. */
typedef struct PssrDrsParams {
    float target_fps;               /* 30 */
    float gpu_target_ms;            /* 30: predicted GPU time an upscale may reach */
    float downscale_threshold_ms;   /* 32: GPU median above this lowers the resolution */
    float upscale_threshold_ms;     /* 25: GPU p90 below this may raise it */
    uint16_t downscale_window_frames; /* 8 */
    uint16_t upscale_window_frames;   /* 120 */
    uint16_t switch_cooldown_frames;  /* 60 */
    uint16_t settle_frames;           /* 3: C3D_GetDrawingTime reports a frame that ended 1-2 frames ago */
    float fill_fraction;            /* 0.75: assumed share of GPU time that scales with pixel count */
} PssrDrsParams;

/* Runtime settings: what a game exposes in its options menu or config file. */
typedef struct PssrConfig {
    PssrUpscaler upscaler;
    PssrResolution resolution;
    float render_scale;  /* FIXED: 0.5 .. 1.0 (default 0.8) */
    float min_scale;     /* DYNAMIC range (default 0.6 .. 1.0) */
    float max_scale;
    float sharpness;     /* SHARPEN strength 0 .. 1 (default 0.2) */
    PssrSharpenAxis sharpen_axis; /* default DIAGONAL */
    PssrDrsParams drs;
    uint32_t cycle_frames; /* development A/B: >0 steps through every profile, this many frames each */
} PssrConfig;

typedef enum PssrColorFormat {
    PSSR_COLOR_RGBA8 = 0, /* 512 KiB */
    PSSR_COLOR_RGB565,    /* 256 KiB */
    PSSR_COLOR_MAX_ENUM = 0x7FFFFFFF,
} PssrColorFormat;

typedef enum PssrDepthFormat {
    PSSR_DEPTH_24_STENCIL8 = 0, /* 512 KiB */
    PSSR_DEPTH_24,              /* 384 KiB */
    PSSR_DEPTH_16,              /* 256 KiB */
    PSSR_DEPTH_MAX_ENUM = 0x7FFFFFFF,
} PssrDepthFormat;

/* Init-time options. pssr_init_info_default gives RGBA8 + D24S8 (1 MiB VRAM), no sharing. */
typedef struct PssrInitInfo {
    PssrColorFormat color_format;
    PssrDepthFormat depth_format;
    /* When the requested target does not fit, try RGB565 + DEPTH16 (512 KiB) before giving up. */
    bool compact_fallback;
    /* VRAM (bytes) that must remain free after the target is allocated; protects the game's textures. */
    uint32_t vram_reserve;
    /* Optional: an existing texture-backed render target to draw scaled worlds into (for example a
     * post-processing pass's offscreen colour). Must be PSSR_TARGET_TEX_WIDTH x PSSR_TARGET_TEX_HEIGHT
     * with a depth buffer. PSSR then allocates no VRAM and never frees it. Both or neither. */
    C3D_RenderTarget* shared_target;
    C3D_Tex* shared_color;
} PssrInitInfo;

/* One finished frame, for the dynamic resolution controller. */
typedef struct PssrFrameTiming {
    float frame_ms;      /* time between two frame starts */
    float cpu_ms;        /* the CPU's own work: frame_ms minus the time blocked in C3D_FrameBegin */
    float gpu_ms;        /* C3D_GetDrawingTime() */
    bool representative; /* false for loading, streaming stalls, menus, video: never steers the scale */
} PssrFrameTiming;

typedef struct PssrTelemetry {
    bool configured;          /* scaling was requested */
    bool active;              /* and is available (false after a fallback) */
    PssrUpscaler upscaler;
    PssrResolution resolution;
    float scale;              /* this frame */
    uint16_t width, height;   /* this frame's world size, screen orientation (400x240 = native) */
    uint32_t scale_changes;
    PssrReason last_reason;
    PssrBottleneck bottleneck;
    float gpu_median_ms, cpu_median_ms; /* DRS sample window medians (0 without samples) */
    uint32_t drs_ignored_frames;        /* non-representative or out-of-range samples */
    uint32_t drs_backoff;               /* upscale window = base << backoff */
    uint32_t frames;                    /* pssr_frame_begin calls */
    uint32_t native_frames;             /* frames rendered at native size */
    uint32_t reconstructions;           /* reconstruction passes drawn (per eye) */
    uint32_t sharpen_fallbacks;         /* SHARPEN drawn as BILINEAR: the caller reserved the TEV stages */
    uint32_t fallback_events;           /* allocation or initialisation failures that disabled scaling */
    uint32_t vram_bytes;                /* VRAM PSSR holds (0 with a shared target) */
    PssrColorFormat color_format;       /* of the target in use */
    PssrDepthFormat depth_format;
    uint32_t tev_stages;                /* configured by the last reconstruction */
    float last_submit_cpu_ms;           /* CPU time spent issuing the last reconstruction (not GPU time) */
    const char* error;                  /* "" or why scaling is unavailable */
} PssrTelemetry;

/* ---- Configuration (host-buildable, no GPU) ---- */

void pssr_config_default(PssrConfig* config);
void pssr_init_info_default(PssrInitInfo* info);
/* True when the config asks for a reduced resolution (upscaler != OFF and resolution != NATIVE). */
bool pssr_config_enabled(const PssrConfig* config);
/* Config-file keys: upscaler (off|nearest|bilinear|sharpen), resolution (native|fixed|dynamic),
 * render_scale (0.5..1.0 or a profile name), sharpness, sharpen_axis, min_scale, max_scale, target_fps,
 * drs_gpu_target_ms, drs_downscale_threshold_ms, drs_upscale_threshold_ms, drs_fill_fraction,
 * drs_downscale_window_frames, drs_upscale_window_frames, drs_switch_cooldown_frames, drs_settle_frames,
 * cycle_frames. Returns true when `key` belongs to PSSR (an invalid value is ignored). */
bool pssr_config_set(PssrConfig* config, const char* key, const char* value);
/* Clamps every field into its valid range; returns false if anything had to change. */
bool pssr_config_sanitize(PssrConfig* config);

/* Resolution profiles: 0 native (1.0), ultra_quality (0.9), quality (0.8), balanced (0.7),
 * performance (0.6), ultra_performance (0.5). */
unsigned pssr_profile_count(void);
const char* pssr_profile_name(unsigned index);
float pssr_profile_scale(unsigned index);
/* World size for a scale (clamped to 0.5..1.0), screen orientation; 5:3 for every profile. */
void pssr_size_for_scale(float scale, uint16_t* width, uint16_t* height);

const char* pssr_upscaler_name(PssrUpscaler upscaler);
const char* pssr_resolution_name(PssrResolution resolution);
const char* pssr_axis_name(PssrSharpenAxis axis);
const char* pssr_bottleneck_name(PssrBottleneck bottleneck);
const char* pssr_reason_name(PssrReason reason);

/* ---- Lifetime (after C3D_Init) ---- */

/* `info` and `config` may be NULL (defaults: off). Allocates the target only when `config` enables
 * scaling. Returns false when scaling was requested and is unavailable (see telemetry error); the game
 * keeps rendering natively through the same calls either way. */
bool pssr_init(const PssrInitInfo* info, const PssrConfig* config);
/* Frees everything PSSR allocated. The GPU must be idle (e.g. after C3D_FrameEnd + a blocking
 * C3D_FrameBegin/End pair, or before C3D_Fini). */
void pssr_exit(void);

/* Stores a new configuration; the next pssr_frame_begin applies it (allocating the target on demand,
 * releasing it when switched off). Safe to call at any time, e.g. from a menu. */
void pssr_set_config(const PssrConfig* config);
/* The configuration in effect (sanitised), or the pending one if pssr_set_config was just called. */
void pssr_get_config(PssrConfig* out);
const PssrTelemetry* pssr_get_telemetry(void);

/* ---- Per frame ---- */

/* Draw this frame at native size (menus, title screen, pre-rendered video). */
#define PSSR_FRAME_NATIVE 1u

/* Call right after C3D_FrameBegin. C3D_FrameBegin must have waited for the previous frame's GPU work
 * (any flags without C3D_FRAME_NONBLOCK): a pending configuration may free or allocate the target. */
void pssr_frame_begin(uint32_t flags);

/* Clears and binds this eye's world target. Scaled frame: the PSSR (or shared) offscreen target with
 * a reduced viewport at the same origin, so the projection stays unchanged. Native frame: clears and
 * binds `native_target` (your display target, or your own offscreen target). `clear_color` is
 * 0xRRGGBBAA, packed to the target's colour format. Returns true when the frame is scaled.
 * Inside the world, do not call C3D_FrameDrawOn or C3D_SetViewport; scale your scissor rectangles by
 * pssr_world_size if you use any. */
bool pssr_world_begin(C3D_RenderTarget* native_target, uint32_t clear_color, uint32_t clear_depth);

/* True between pssr_world_begin and pssr_world_end of a scaled frame. */
bool pssr_world_scaled(void);
/* This frame's world viewport in the tilted target (w along the 240 axis, h along the 400 axis). */
void pssr_world_viewport(uint16_t* w, uint16_t* h);

/* Scaled frame: ends offscreen drawing, binds `display` with its full viewport and draws the
 * reconstruction (one draw call, 18 triangles). Native frame: does nothing and returns false (your
 * native target is still bound). Afterwards draw the HUD; PSSR changed the shader program, attribute
 * and buffer state, texture units 0-2, the TEV, depth/alpha test, blending, culling, fog and scissor. */
bool pssr_world_end(C3D_RenderTarget* display);

/* Advanced form of pssr_world_end, for a colour pass in the same draw (grading, tone mapping):
 * sets up the reconstruction and returns the first TEV stage you may configure (1 for Nearest and
 * Bilinear, 4 for Sharpen), or -1 on a native frame. Use GPU_PREVIOUS as your input in those stages.
 * When Sharpen would leave fewer than `reserved_stages` free, the pass falls back to Bilinear (counted
 * in sharpen_fallbacks). Then call pssr_resolve_draw. */
int pssr_resolve_begin(C3D_RenderTarget* display, unsigned reserved_stages);
void pssr_resolve_draw(void);

/* DRS input, once per finished frame. Ignored unless the resolution is DYNAMIC. */
void pssr_observe(const PssrFrameTiming* timing);

#ifdef __cplusplus
}
#endif
