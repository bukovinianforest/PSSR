// Profiles, configuration parsing and sanitising, reconstruction-pass mapping. Host-buildable.
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core.h"
#include "pssr/pssr.h"

namespace pssr {

const Profile kProfiles[kProfileCount] = {
    {"native", 1.00f, 400, 240},       {"ultra_quality", 0.90f, 360, 216},
    {"quality", 0.80f, 320, 192},      {"balanced", 0.70f, 280, 168},
    {"performance", 0.60f, 240, 144},  {"ultra_performance", 0.50f, 200, 120},
};

float clampScale(float s) {
    if (!isFinite(s)) return kMaxScale;
    return s < kMinScale ? kMinScale : (s > kMaxScale ? kMaxScale : s);
}

Viewport viewportForScale(float scale) {
    const float s = clampScale(scale);
    const long width = std::lround(400.0f * s);  // screen orientation
    const long height = (width * 3 + 2) / 5;     // round(width * 3 / 5): 5:3 for every profile
    Viewport vp;
    vp.w = uint16_t(height > 240 ? 240 : height);
    vp.h = uint16_t(width > 400 ? 400 : width);
    return vp;
}

uint32_t nearestProfile(float scale) {
    const float s = clampScale(scale);
    uint32_t best = 0;
    float best_d = 2.0f;
    for (uint32_t i = 0; i < kProfileCount; ++i) {
        const float d = std::fabs(kProfiles[i].scale - s);
        if (d < best_d - 1e-6f) { best = i; best_d = d; }
    }
    return best;
}

uint32_t targetBytes(int color_format, int depth_format) {
    const uint32_t texels = uint32_t(kTargetTexWidth) * kTargetTexHeight;
    const uint32_t color = color_format == PSSR_COLOR_RGB565 ? 2 : 4;
    const uint32_t depth = depth_format == PSSR_DEPTH_16 ? 2 : (depth_format == PSSR_DEPTH_24 ? 3 : 4);
    return texels * (color + depth);
}

PresentUniforms presentUniforms(Viewport vp, bool taps, Axis axis) {
    PresentUniforms out{};
    // Per axis: N output pixels, n source texels, T texels of texture size.
    struct AxisMap { float N, n, T, off; };
    const bool tap_u = taps && axis != Axis::Horizontal;  // screen vertical = texture u
    const bool tap_v = taps && axis != Axis::Vertical;    // screen horizontal = texture v
    const AxisMap axes[2] = {{240.0f, float(vp.w), float(kTargetTexWidth), tap_u ? 1.0f : 0.0f},
                             {400.0f, float(vp.h), float(kTargetTexHeight), tap_v ? 1.0f : 0.0f}};
    for (int i = 0; i < 2; ++i) {
        const AxisMap& a = axes[i];
        const float half = a.N * 0.5f;
        const float base = 0.5f + kEdgeEpsilonTexels;
        const float k = (a.n - 1.0f - 2.0f * kEdgeEpsilonTexels) / (a.N - 1.0f);  // source texels per output pixel
        // s(x_clip) = base + (half - .5) k + half k x_clip, divided by the texture size.
        out.tcm[2 * i] = (base + (half - 0.5f) * k) / a.T;
        out.tcm[2 * i + 1] = half * k / a.T;
        out.tap[i] = a.off / a.T;
        if (a.off > 0) {
            // Inner line: output position where s = base + off, as a clip-space inset from the edge.
            out.geo[i] = (0.5f + a.off / k) / half;
            // Tap mask at the outer edge (x_out = 0): (s(0) - base) / off; 1 on the inner lines.
            out.geo[2 + i] = -0.5f * k / a.off;
        } else {
            out.geo[i] = 0.0f;      // inner lines on the edge: zero-area border cells
            out.geo[2 + i] = 1.0f;  // no tap on this axis
        }
    }
    return out;
}

TapCoords sampleCoords(const PresentUniforms& u, bool v_axis, float out_pixel_centre) {
    const int i = v_axis ? 1 : 0;
    const float N = v_axis ? 400.0f : 240.0f, T = v_axis ? float(kTargetTexHeight) : float(kTargetTexWidth);
    const float half = N * 0.5f;
    const float x_clip = out_pixel_centre / half - 1.0f;
    const float c = (u.tcm[2 * i] + x_clip * u.tcm[2 * i + 1]) * T;
    // The mask is linear between the grid lines: edge (|x|=1) -> outer value, inner line -> 1.
    const float inset = u.geo[i], outer = u.geo[2 + i];
    const float from_edge = 1.0f - std::fabs(x_clip);  // clip units from the nearer edge
    float m = 1.0f;
    if (inset > 0 && from_edge < inset) m = outer + (1.0f - outer) * (from_edge / inset);
    const float t = u.tap[i] * m * T;
    return {c, c - t, c + t};
}

namespace {
bool parseFloat(const char* v, float* out) {
    char* end = nullptr;
    const float f = std::strtof(v, &end);
    if (end == v || !isFinite(f)) return false;
    *out = f;
    return true;
}
bool parseU32(const char* v, uint32_t limit, uint32_t* out) {
    char* end = nullptr;
    const long n = std::strtol(v, &end, 10);
    if (end == v || n < 0 || uint64_t(n) > limit) return false;
    *out = uint32_t(n);
    return true;
}
bool parseU16(const char* v, uint16_t* out) {
    uint32_t n = 0;
    if (!parseU32(v, 4096, &n)) return false;
    *out = uint16_t(n);
    return true;
}
bool eq(const char* a, const char* b) { return !std::strcmp(a, b); }
}  // namespace

}  // namespace pssr

using namespace pssr;

extern "C" {

void pssr_config_default(PssrConfig* c) {
    if (!c) return;
    *c = PssrConfig{};
    c->upscaler = PSSR_UPSCALER_OFF;
    c->resolution = PSSR_RESOLUTION_NATIVE;
    c->render_scale = 0.80f;
    c->min_scale = 0.60f;
    c->max_scale = 1.00f;
    c->sharpness = 0.20f;
    c->sharpen_axis = PSSR_AXIS_DIAGONAL;
    PssrDrsParams& d = c->drs;
    d.target_fps = 30.0f;
    d.gpu_target_ms = 30.0f;
    d.downscale_threshold_ms = 32.0f;
    d.upscale_threshold_ms = 25.0f;
    d.downscale_window_frames = 8;
    d.upscale_window_frames = 120;
    d.switch_cooldown_frames = 60;
    d.settle_frames = 3;
    d.fill_fraction = 0.75f;
    c->cycle_frames = 0;
}

void pssr_init_info_default(PssrInitInfo* info) {
    if (!info) return;
    *info = PssrInitInfo{};
    info->color_format = PSSR_COLOR_RGBA8;
    info->depth_format = PSSR_DEPTH_24_STENCIL8;
}

bool pssr_config_enabled(const PssrConfig* c) {
    return c && c->upscaler != PSSR_UPSCALER_OFF && c->resolution != PSSR_RESOLUTION_NATIVE;
}

bool pssr_config_set(PssrConfig* cfg, const char* key, const char* v) {
    if (!cfg || !key || !v) return false;
    PssrDrsParams& d = cfg->drs;
    float f = 0;
    if (eq(key, "upscaler")) {
        if (eq(v, "off") || eq(v, "disabled") || eq(v, "0")) cfg->upscaler = PSSR_UPSCALER_OFF;
        else if (eq(v, "nearest")) cfg->upscaler = PSSR_UPSCALER_NEAREST;
        else if (eq(v, "bilinear")) cfg->upscaler = PSSR_UPSCALER_BILINEAR;
        else if (eq(v, "sharpen") || eq(v, "picasharpen")) cfg->upscaler = PSSR_UPSCALER_SHARPEN;
        return true;
    }
    if (eq(key, "resolution")) {
        if (eq(v, "native")) cfg->resolution = PSSR_RESOLUTION_NATIVE;
        else if (eq(v, "fixed")) cfg->resolution = PSSR_RESOLUTION_FIXED;
        else if (eq(v, "dynamic")) cfg->resolution = PSSR_RESOLUTION_DYNAMIC;
        return true;
    }
    if (eq(key, "render_scale")) {
        for (const auto& p : kProfiles)
            if (eq(v, p.name)) { cfg->render_scale = p.scale; return true; }
        if (parseFloat(v, &f)) cfg->render_scale = f;
        return true;
    }
    if (eq(key, "sharpen_axis")) {
        if (eq(v, "horizontal")) cfg->sharpen_axis = PSSR_AXIS_HORIZONTAL;
        else if (eq(v, "vertical")) cfg->sharpen_axis = PSSR_AXIS_VERTICAL;
        else if (eq(v, "diagonal")) cfg->sharpen_axis = PSSR_AXIS_DIAGONAL;
        return true;
    }
    struct FloatKey { const char* name; float* field; };
    const FloatKey floats[] = {
        {"sharpness", &cfg->sharpness},
        {"min_scale", &cfg->min_scale},
        {"max_scale", &cfg->max_scale},
        {"target_fps", &d.target_fps},
        {"drs_gpu_target_ms", &d.gpu_target_ms},
        {"drs_downscale_threshold_ms", &d.downscale_threshold_ms},
        {"drs_upscale_threshold_ms", &d.upscale_threshold_ms},
        {"drs_fill_fraction", &d.fill_fraction},
    };
    for (const auto& k : floats)
        if (eq(key, k.name)) { if (parseFloat(v, &f)) *k.field = f; return true; }
    struct U16Key { const char* name; uint16_t* field; };
    const U16Key shorts[] = {
        {"drs_downscale_window_frames", &d.downscale_window_frames},
        {"drs_upscale_window_frames", &d.upscale_window_frames},
        {"drs_switch_cooldown_frames", &d.switch_cooldown_frames},
        {"drs_settle_frames", &d.settle_frames},
    };
    for (const auto& k : shorts)
        if (eq(key, k.name)) { parseU16(v, k.field); return true; }
    if (eq(key, "cycle_frames")) { parseU32(v, 1u << 20, &cfg->cycle_frames); return true; }
    return false;
}

bool pssr_config_sanitize(PssrConfig* cfg) {
    if (!cfg) return false;
    bool ok = true;
    auto setF = [&](float* x, float v) { if (!(*x == v)) { *x = v; ok = false; } };
    auto setU = [&](uint16_t* x, uint16_t v) { if (*x != v) { *x = v; ok = false; } };
    if (unsigned(cfg->upscaler) > PSSR_UPSCALER_SHARPEN) { cfg->upscaler = PSSR_UPSCALER_OFF; ok = false; }
    if (unsigned(cfg->resolution) > PSSR_RESOLUTION_DYNAMIC) { cfg->resolution = PSSR_RESOLUTION_NATIVE; ok = false; }
    if (unsigned(cfg->sharpen_axis) > PSSR_AXIS_DIAGONAL) { cfg->sharpen_axis = PSSR_AXIS_DIAGONAL; ok = false; }
    setF(&cfg->render_scale, clampScale(cfg->render_scale));
    setF(&cfg->min_scale, clampScale(cfg->min_scale));
    setF(&cfg->max_scale, clampScale(cfg->max_scale));
    if (cfg->min_scale > cfg->max_scale) setF(&cfg->min_scale, cfg->max_scale);
    if (!isFinite(cfg->sharpness) || cfg->sharpness < 0) setF(&cfg->sharpness, 0);
    if (cfg->sharpness > 1) setF(&cfg->sharpness, 1);
    PssrDrsParams& d = cfg->drs;
    if (!isFinite(d.target_fps) || d.target_fps < 1) setF(&d.target_fps, 30);
    auto positive = [&](float* x, float fallback) { if (!isFinite(*x) || *x <= 0) setF(x, fallback); };
    positive(&d.gpu_target_ms, 30);
    positive(&d.downscale_threshold_ms, 32);
    positive(&d.upscale_threshold_ms, 25);
    if (d.upscale_threshold_ms > d.downscale_threshold_ms) setF(&d.upscale_threshold_ms, d.downscale_threshold_ms);
    if (!isFinite(d.fill_fraction) || d.fill_fraction < 0) setF(&d.fill_fraction, 0);
    if (d.fill_fraction > 1) setF(&d.fill_fraction, 1);
    if (d.downscale_window_frames < 3) setU(&d.downscale_window_frames, 3);
    if (d.upscale_window_frames < 8) setU(&d.upscale_window_frames, 8);
    if (d.upscale_window_frames > 240) setU(&d.upscale_window_frames, 240);  // back-off doubles it up to 4x
    if (d.downscale_window_frames > d.upscale_window_frames) setU(&d.downscale_window_frames, d.upscale_window_frames);
    if (d.settle_frames > 30) setU(&d.settle_frames, 30);
    return ok;
}

unsigned pssr_profile_count(void) { return kProfileCount; }
const char* pssr_profile_name(unsigned i) { return i < kProfileCount ? kProfiles[i].name : ""; }
float pssr_profile_scale(unsigned i) { return i < kProfileCount ? kProfiles[i].scale : 1.0f; }

void pssr_size_for_scale(float scale, uint16_t* width, uint16_t* height) {
    const Viewport vp = viewportForScale(scale);
    if (width) *width = vp.screenWidth();
    if (height) *height = vp.screenHeight();
}

const char* pssr_upscaler_name(PssrUpscaler m) {
    switch (m) {
        case PSSR_UPSCALER_NEAREST: return "nearest";
        case PSSR_UPSCALER_BILINEAR: return "bilinear";
        case PSSR_UPSCALER_SHARPEN: return "sharpen";
        default: return "off";
    }
}
const char* pssr_resolution_name(PssrResolution m) {
    switch (m) {
        case PSSR_RESOLUTION_FIXED: return "fixed";
        case PSSR_RESOLUTION_DYNAMIC: return "dynamic";
        default: return "native";
    }
}
const char* pssr_axis_name(PssrSharpenAxis a) {
    switch (a) {
        case PSSR_AXIS_HORIZONTAL: return "horizontal";
        case PSSR_AXIS_VERTICAL: return "vertical";
        default: return "diagonal";
    }
}
const char* pssr_bottleneck_name(PssrBottleneck b) {
    switch (b) {
        case PSSR_BOTTLENECK_NONE: return "none";
        case PSSR_BOTTLENECK_GPU: return "gpu";
        case PSSR_BOTTLENECK_CPU: return "cpu";
        default: return "unknown";
    }
}
const char* pssr_reason_name(PssrReason r) {
    switch (r) {
        case PSSR_REASON_GPU_OVER_BUDGET: return "gpu_over_budget";
        case PSSR_REASON_GPU_HEADROOM: return "gpu_headroom";
        case PSSR_REASON_CYCLE: return "cycle";
        case PSSR_REASON_FIXED: return "fixed";
        default: return "none";
    }
}

}  // extern "C"
