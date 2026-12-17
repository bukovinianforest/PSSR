// Public API contracts against the mock citro3d: frame flow, configuration applied at the next frame,
// the target allocated on demand and released by Off, VRAM guards and the compact fallback, shared
// targets, the native-frame flag, reserved TEV stages, stereo ordering, DRS through pssr_observe and
// no allocation per frame. Mock calls only: no rasterizer, no GPU timing.
#include <cstdio>
#include <cstring>

#include "pssr/pssr.h"

static unsigned checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

static C3D_RenderTarget display, display_right;

static PssrConfig config(PssrUpscaler up, PssrResolution res, float scale = 0.8f) {
    PssrConfig c;
    pssr_config_default(&c);
    c.upscaler = up;
    c.resolution = res;
    c.render_scale = scale;
    return c;
}

// One mono frame; returns whether it was scaled.
static bool frame(uint32_t flags = 0) {
    pssr_frame_begin(flags);
    const bool scaled = pssr_world_begin(&display, 0x334455FFu, 0);
    const bool rebuilt = pssr_world_end(&display);
    CHECK(scaled == rebuilt);
    CHECK(mock_gpu::target == &display);  // the HUD always draws on the display
    return scaled;
}

static void testUninitialised() {
    mock_gpu::reset();
    CHECK(!pssr_world_begin(&display, 0x11223344u, 7));
    CHECK(mock_gpu::target == &display && mock_gpu::clears.size() == 1 && mock_gpu::clears[0].color == 0x11223344u &&
          mock_gpu::clears[0].depth == 7);
    CHECK(!pssr_world_end(&display) && pssr_resolve_begin(&display, 0) < 0);
    pssr_frame_begin(0);
    pssr_resolve_draw();
    CHECK(mock_gpu::element_draws == 0 && !mock_gpu::live);
    CHECK(pssr_get_telemetry()->error != nullptr);
}

static void testRuntimeSwitch() {
    mock_gpu::reset();
    const PssrConfig start = config(PSSR_UPSCALER_OFF, PSSR_RESOLUTION_FIXED, 0.7f);
    CHECK(pssr_init(nullptr, &start));
    const PssrTelemetry* t = pssr_get_telemetry();
    CHECK(!t->active && !t->configured && t->vram_bytes == 0 && !mock_gpu::live);
    CHECK(!frame() && t->native_frames == 1);
    PssrConfig got;
    pssr_get_config(&got);
    CHECK(got.render_scale == 0.7f && got.resolution == PSSR_RESOLUTION_FIXED);

    PssrConfig on = config(PSSR_UPSCALER_BILINEAR, PSSR_RESOLUTION_FIXED, 0.8f);
    pssr_set_config(&on);
    CHECK(!t->active);  // not before the next frame
    pssr_get_config(&got);
    CHECK(got.upscaler == PSSR_UPSCALER_BILINEAR);  // a menu reads back the pending choice
    CHECK(frame());
    CHECK(t->active && t->upscaler == PSSR_UPSCALER_BILINEAR && t->vram_bytes == 1048576u && mock_gpu::vram_used == 1048576u);
    CHECK(t->width == 320 && t->height == 192 && t->scale == 0.8f && t->reconstructions == 1 && t->tev_stages == 1);
    uint16_t vw = 0, vh = 0;
    pssr_world_viewport(&vw, &vh);
    CHECK(vw == 192 && vh == 320 && mock_gpu::viewport_w == 192 && mock_gpu::viewport_h == 320);
    CHECK(mock_gpu::clears.back().fb != &display.frameBuf && mock_gpu::clears.back().color == 0x334455FFu);

    // Profile or mode changes reuse everything; dynamic restarts at the top of its range (native frames).
    const unsigned allocs = mock_gpu::allocs;
    PssrConfig dyn = config(PSSR_UPSCALER_SHARPEN, PSSR_RESOLUTION_DYNAMIC);
    pssr_set_config(&dyn);
    CHECK(!frame());
    CHECK(t->active && t->resolution == PSSR_RESOLUTION_DYNAMIC && t->scale == 1.0f && mock_gpu::allocs == allocs);
    // GPU-bound frames lower the scale after the cooldown.
    PssrFrameTiming heavy{};
    heavy.frame_ms = 40; heavy.cpu_ms = 15; heavy.gpu_ms = 38; heavy.representative = true;
    for (int i = 0; i < 70; ++i) { frame(); pssr_observe(&heavy); }
    CHECK(t->scale_changes == 1 && t->last_reason == PSSR_REASON_GPU_OVER_BUDGET && t->bottleneck == PSSR_BOTTLENECK_GPU);
    CHECK(frame() && t->width == 360 && t->height == 216 && t->tev_stages == 4);
    CHECK(t->gpu_median_ms == 38 && t->cpu_median_ms == 15);
    CHECK(mock_gpu::allocs == allocs);  // no allocation per frame

    // Native-frame flag (menus): no scaling, no reconstruction.
    const uint32_t rebuilt = t->reconstructions;
    CHECK(!frame(PSSR_FRAME_NATIVE) && t->reconstructions == rebuilt && t->width == 400);

    // Off: VRAM returned, the choice kept for the menu.
    PssrConfig off = dyn;
    off.upscaler = PSSR_UPSCALER_OFF;
    pssr_set_config(&off);
    CHECK(!frame());
    CHECK(!t->active && t->vram_bytes == 0 && mock_gpu::vram_used == 0);
    pssr_get_config(&got);
    CHECK(got.resolution == PSSR_RESOLUTION_DYNAMIC && got.upscaler == PSSR_UPSCALER_OFF);

    // VRAM short: refused before allocating, the request stays visible.
    mock_gpu::vram_free = 1048576u - 1;
    pssr_set_config(&on);
    CHECK(!frame());
    CHECK(!t->active && t->configured && t->error[0] && t->fallback_events == 1 && mock_gpu::vram_used == 0);
    mock_gpu::vram_free = 64u << 20;
    pssr_set_config(&on);
    CHECK(frame() && t->active && !t->error[0]);
    pssr_exit();
    CHECK(!mock_gpu::live && mock_gpu::vram_used == 0);
}

static void testVramGuards() {
    mock_gpu::reset();
    PssrInitInfo info;
    pssr_init_info_default(&info);
    info.vram_reserve = 2u << 20;
    mock_gpu::vram_free = 3u << 20;  // 1 MiB target + 2 MiB reserve fits exactly
    PssrConfig on = config(PSSR_UPSCALER_NEAREST, PSSR_RESOLUTION_FIXED, 0.5f);
    CHECK(pssr_init(&info, &on));
    CHECK(frame() && pssr_get_telemetry()->width == 200 && pssr_get_telemetry()->height == 120);
    pssr_exit();
    mock_gpu::vram_free = (3u << 20) - 1;
    CHECK(!pssr_init(&info, &on));  // reserve protected
    CHECK(!frame() && pssr_get_telemetry()->fallback_events == 1 && !mock_gpu::vram_used);
    pssr_exit();
    // Compact fallback: RGB565 + D16 (512 KiB) when RGBA8 + D24S8 does not fit.
    info.vram_reserve = 0;
    info.compact_fallback = true;
    mock_gpu::vram_free = 600u << 10;
    CHECK(pssr_init(&info, &on));
    const PssrTelemetry* t = pssr_get_telemetry();
    CHECK(t->active && t->vram_bytes == 524288u && t->color_format == PSSR_COLOR_RGB565 && t->depth_format == PSSR_DEPTH_16);
    CHECK(frame());
    pssr_exit();
    CHECK(!mock_gpu::live && !mock_gpu::vram_used);
    // Pass initialisation failure: the owned target is released again.
    mock_gpu::reset();
    mock_gpu::fail_uniform = true;
    CHECK(!pssr_init(nullptr, &on));
    CHECK(!pssr_get_telemetry()->active && !mock_gpu::vram_used && !frame());
    pssr_exit();
    CHECK(!mock_gpu::live);
}

static void testSharedTarget() {
    mock_gpu::reset();
    static unsigned char texels[4];
    C3D_Tex color{};
    color.data = texels; color.width = 256; color.height = 512;
    C3D_RenderTarget post{};
    post.frameBuf.depthBuf = texels;
    PssrInitInfo info;
    pssr_init_info_default(&info);
    info.shared_target = &post;
    info.shared_color = &color;
    mock_gpu::vram_free = 0;  // sharing needs no VRAM
    PssrConfig on = config(PSSR_UPSCALER_SHARPEN, PSSR_RESOLUTION_FIXED, 0.6f);
    CHECK(pssr_init(&info, &on));
    const PssrTelemetry* t = pssr_get_telemetry();
    CHECK(t->active && t->vram_bytes == 0);
    pssr_frame_begin(0);
    CHECK(pssr_world_begin(&post, 0, 0) && mock_gpu::framebuf == &post.frameBuf && mock_gpu::viewport_w == 144);
    // A colour-grading caller keeps three stages: Sharpen falls back to Bilinear.
    CHECK(pssr_resolve_begin(&display, 3) == 1 && t->sharpen_fallbacks == 1);
    pssr_resolve_draw();
    CHECK(t->reconstructions == 1 && mock_gpu::target == &display);
    pssr_frame_begin(0);
    pssr_world_begin(&post, 0, 0);
    CHECK(pssr_resolve_begin(&display, 2) == 4 && t->sharpen_fallbacks == 1);
    pssr_resolve_draw();
    // Off keeps the shared target (it is the caller's); exit never frees it.
    PssrConfig off = on;
    off.upscaler = PSSR_UPSCALER_OFF;
    pssr_set_config(&off);
    pssr_frame_begin(0);
    CHECK(!pssr_world_begin(&post, 0, 0) && mock_gpu::target == &post);  // native: the caller's own target
    CHECK(!pssr_world_end(&display));
    pssr_exit();
    CHECK(color.data == texels);
    // Wrong size or no depth buffer: rejected, never scaled.
    post.frameBuf.depthBuf = nullptr;
    CHECK(!pssr_init(&info, &on) && !pssr_get_telemetry()->active);
    pssr_exit();
    post.frameBuf.depthBuf = texels;
    color.height = 256;
    CHECK(!pssr_init(&info, &on));
    CHECK(!pssr_get_telemetry()->active && pssr_get_telemetry()->error[0]);
    pssr_exit();
    CHECK(!mock_gpu::live);
}

static void testStereoAndCycle() {
    mock_gpu::reset();
    PssrConfig on = config(PSSR_UPSCALER_BILINEAR, PSSR_RESOLUTION_FIXED, 0.7f);
    CHECK(pssr_init(nullptr, &on));
    pssr_frame_begin(0);
    CHECK(pssr_world_begin(&display, 0, 0) && pssr_world_scaled());
    CHECK(pssr_world_end(&display) && !pssr_world_scaled());
    const unsigned draws_left = mock_gpu::element_draws;
    CHECK(pssr_world_begin(&display_right, 0, 0));
    // The right eye's clear must follow a split that queued the left eye's reconstruction.
    CHECK(mock_gpu::last_split_event + 1 == mock_gpu::last_clear_event && draws_left == 1);
    CHECK(pssr_world_end(&display_right) && mock_gpu::target == &display_right);
    CHECK(pssr_get_telemetry()->reconstructions == 2);
    // A world begun and never ended is dropped at the next frame.
    pssr_frame_begin(0);
    pssr_world_begin(&display, 0, 0);
    pssr_frame_begin(0);
    CHECK(!pssr_world_end(&display));
    // Cycle: every profile in turn.
    PssrConfig cyc = on;
    cyc.cycle_frames = 2;
    pssr_set_config(&cyc);
    uint16_t widths[12];
    for (int i = 0; i < 12; ++i) { frame(); widths[i] = pssr_get_telemetry()->width; }
    CHECK(widths[0] == 400 && widths[2] == 360 && widths[4] == 320 && widths[10] == 200 && widths[11] == 200);
    CHECK(pssr_get_telemetry()->last_reason == PSSR_REASON_CYCLE);
    pssr_exit();
    CHECK(!mock_gpu::live);
}

int main() {
    testUninitialised();
    testRuntimeSwitch();
    testVramGuards();
    testSharedTarget();
    testStereoAndCycle();
    std::printf("pssr api: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
