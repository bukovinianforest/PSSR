// Public frame API: configuration changes at frame boundaries, scale choice, world target binding,
// reconstruction, dynamic resolution and telemetry. One instance (the top screen).
#include "pssr/pssr.h"

#include "core.h"
#include "drs.h"
#include "pass.h"
#include "target.h"

namespace pssr {
namespace {

float msSince(uint64_t tick) { return float(svcGetSystemTick() - tick) / float(SYSCLOCK_ARM11 / 1000); }

struct State {
    bool initialized = false;
    PssrInitInfo info{};
    PssrConfig cfg{};
    PssrConfig pending{};
    bool pending_set = false;
    bool share_invalid = false;  // a shared target was given and rejected: never scale
    OffscreenTarget target;
    ReconstructionPass pass;
    DynamicResolution drs;
    PssrTelemetry tel{};
    Viewport frame_vp;
    bool world_open = false;     // scaled world_begin without its resolve yet
    bool resolve_ready = false;  // resolve_begin done, resolve_draw pending
    uint64_t resolve_tick = 0;
    uint32_t scaled_frames = 0, cycle_index = 0;
};
State g;

void resetTelemetry() {
    g.tel = PssrTelemetry{};
    g.tel.scale = 1.0f;
    g.tel.width = 400;
    g.tel.height = 240;
    g.tel.error = "";
}

bool tryCreate(int color, int depth, bool* vram_short) {
    const uint32_t bytes = targetBytes(color, depth);
    if (vramSpaceFree() < uint64_t(bytes) + g.info.vram_reserve) {
        // Allocating anyway would push the game's textures out of VRAM.
        *vram_short = true;
        return false;
    }
    if (!g.target.create(color, depth)) return false;
    g.tel.vram_bytes = bytes;
    g.tel.color_format = PssrColorFormat(color);
    g.tel.depth_format = PssrDepthFormat(depth);
    return true;
}

bool allocateTarget() {
    if (g.info.shared_target || g.info.shared_color) {
        if (!g.share_invalid && g.target.share(g.info.shared_target, g.info.shared_color)) {
            g.tel.vram_bytes = 0;
            return true;
        }
        g.share_invalid = true;
        g.tel.error = "shared target must be a 256x512 texture-backed render target";
        return false;
    }
    bool vram_short = false;
    if (tryCreate(g.info.color_format, g.info.depth_format, &vram_short)) return true;
    const bool compact = g.info.color_format == PSSR_COLOR_RGB565 && g.info.depth_format == PSSR_DEPTH_16;
    if (g.info.compact_fallback && !compact && tryCreate(PSSR_COLOR_RGB565, PSSR_DEPTH_16, &vram_short)) return true;
    g.tel.error = vram_short ? "not enough free VRAM for the offscreen target" : "offscreen target allocation failed";
    return false;
}

void releaseOwnedTarget() {
    if (g.target.owned()) g.target.release();
    if (!g.target.ready()) g.tel.vram_bytes = 0;
}

// Allocates what is missing and restarts the controller at the top of its range.
void setup(const PssrConfig& c) {
    g.cfg = c;
    g.tel.configured = true;
    g.tel.upscaler = c.upscaler;
    g.tel.resolution = c.resolution;
    g.tel.error = "";
    bool ok = g.target.ready() || allocateTarget();
    if (ok && !g.pass.ready() && !g.pass.init()) {
        ok = false;
        g.pass.shutdown();
        g.tel.error = "reconstruction pass initialisation failed";
        releaseOwnedTarget();
    }
    g.tel.active = ok;
    if (!ok) ++g.tel.fallback_events;
    g.drs.configure(c.drs, c.min_scale, c.max_scale, c.max_scale);
    g.scaled_frames = g.cycle_index = 0;
}

void apply(const PssrConfig& requested) {
    PssrConfig c = requested;
    pssr_config_sanitize(&c);
    if (!pssr_config_enabled(&c)) {
        // Off: native frames draw as before, and the owned target's VRAM goes back to the game (the
        // GPU finished the last frame). A shared target stays the caller's.
        g.cfg = c;
        g.tel.configured = false;
        g.tel.active = false;
        g.tel.upscaler = c.upscaler;
        g.tel.resolution = c.resolution;
        g.tel.error = "";
        releaseOwnedTarget();
        return;
    }
    setup(c);
}

}  // namespace
}  // namespace pssr

using namespace pssr;

extern "C" {

bool pssr_init(const PssrInitInfo* info, const PssrConfig* config) {
    if (g.initialized) pssr_exit();
    if (info) g.info = *info;
    else pssr_init_info_default(&g.info);
    if (config) g.cfg = *config;
    else pssr_config_default(&g.cfg);
    pssr_config_sanitize(&g.cfg);
    g.pending_set = false;
    g.share_invalid = false;
    g.world_open = g.resolve_ready = false;
    g.frame_vp = Viewport();
    resetTelemetry();
    g.tel.upscaler = g.cfg.upscaler;
    g.tel.resolution = g.cfg.resolution;
    g.drs.configure(g.cfg.drs, g.cfg.min_scale, g.cfg.max_scale, g.cfg.max_scale);
    g.initialized = true;
    if (!pssr_config_enabled(&g.cfg)) return true;
    setup(g.cfg);
    return g.tel.active;
}

void pssr_exit(void) {
    g.target.release();
    g.pass.shutdown();
    g.initialized = false;
    g.pending_set = false;
    g.world_open = g.resolve_ready = false;
    g.frame_vp = Viewport();
    resetTelemetry();
}

void pssr_set_config(const PssrConfig* config) {
    if (!config) return;
    g.pending = *config;
    g.pending_set = true;
}

void pssr_get_config(PssrConfig* out) {
    if (!out) return;
    *out = g.pending_set ? g.pending : g.cfg;
    if (g.pending_set) pssr_config_sanitize(out);
}

const PssrTelemetry* pssr_get_telemetry(void) {
    if (!g.tel.error) g.tel.error = "";
    return &g.tel;
}

void pssr_frame_begin(uint32_t flags) {
    if (!g.initialized) return;
    g.target.cancel();  // a world begun last frame and never resolved
    g.world_open = g.resolve_ready = false;
    if (g.pending_set) {  // the GPU has finished the previous frame: targets may change here
        g.pending_set = false;
        apply(g.pending);
    }
    ++g.tel.frames;
    g.frame_vp = Viewport();
    float s = 1.0f;
    if (g.tel.active && !(flags & PSSR_FRAME_NATIVE)) {
        if (g.cfg.cycle_frames) {
            const uint32_t index = (g.scaled_frames / g.cfg.cycle_frames) % kProfileCount;
            if (index != g.cycle_index) {
                g.cycle_index = index;
                ++g.tel.scale_changes;
                g.tel.last_reason = PSSR_REASON_CYCLE;
            }
            s = kProfiles[index].scale;
        } else if (g.cfg.resolution == PSSR_RESOLUTION_FIXED) {
            s = g.cfg.render_scale;
            g.tel.last_reason = PSSR_REASON_FIXED;
        } else {
            s = g.drs.scale();
        }
        ++g.scaled_frames;
        g.frame_vp = viewportForScale(s);
        if (g.frame_vp.native()) s = 1.0f;
    }
    if (g.frame_vp.native()) ++g.tel.native_frames;
    g.tel.scale = s;
    g.tel.width = g.frame_vp.screenWidth();
    g.tel.height = g.frame_vp.screenHeight();
}

bool pssr_world_begin(C3D_RenderTarget* native_target, uint32_t clear_color, uint32_t clear_depth) {
    g.world_open = g.resolve_ready = false;
    if (g.initialized && g.tel.active && !g.frame_vp.native() && g.target.ready()) {
        g.target.begin(clear_color, clear_depth, g.frame_vp.w, g.frame_vp.h);
        g.world_open = true;
        return true;
    }
    if (native_target) {
        C3D_RenderTargetClear(native_target, C3D_CLEAR_ALL,
                              packClearColor(native_target->frameBuf.colorFmt, clear_color), clear_depth);
        C3D_FrameDrawOn(native_target);
    }
    return false;
}

bool pssr_world_scaled(void) { return g.world_open; }

void pssr_world_viewport(uint16_t* w, uint16_t* h) {
    if (w) *w = g.frame_vp.w;
    if (h) *h = g.frame_vp.h;
}

int pssr_resolve_begin(C3D_RenderTarget* display, unsigned reserved_stages) {
    g.resolve_ready = false;
    if (!g.world_open || !display) return -1;
    g.world_open = false;
    if (!g.target.beginResolve(display)) return -1;
    g.resolve_tick = svcGetSystemTick();
    bool fell_back = false;
    const unsigned first = g.pass.setup(g.target.color(), g.frame_vp, g.cfg.upscaler, g.cfg.sharpness,
                                        Axis(g.cfg.sharpen_axis), reserved_stages, &fell_back);
    if (!first) return -1;
    if (fell_back) ++g.tel.sharpen_fallbacks;
    g.tel.tev_stages = first;
    g.resolve_ready = true;
    return int(first);
}

void pssr_resolve_draw(void) {
    if (!g.resolve_ready) return;
    g.resolve_ready = false;
    g.pass.draw();
    ++g.tel.reconstructions;
    g.tel.last_submit_cpu_ms = msSince(g.resolve_tick);
}

bool pssr_world_end(C3D_RenderTarget* display) {
    if (pssr_resolve_begin(display, 0) < 0) return false;
    pssr_resolve_draw();
    return true;
}

void pssr_observe(const PssrFrameTiming* t) {
    if (!g.initialized || !t || !g.tel.active) return;
    if (g.cfg.resolution == PSSR_RESOLUTION_DYNAMIC && !g.cfg.cycle_frames) {
        g.drs.observe(*t);
        g.tel.scale_changes = g.drs.changes();
        g.tel.last_reason = g.drs.lastReason();
        g.tel.bottleneck = g.drs.bottleneck();
        g.tel.gpu_median_ms = g.drs.gpuMedian();
        g.tel.cpu_median_ms = g.drs.cpuMedian();
        g.tel.drs_ignored_frames = g.drs.ignoredFrames();
        g.tel.drs_backoff = g.drs.backoff();
    } else if (t->representative && t->gpu_ms > 0) {
        g.tel.bottleneck = t->gpu_ms >= t->cpu_ms ? PSSR_BOTTLENECK_GPU : PSSR_BOTTLENECK_CPU;
    }
}

}  // extern "C"
