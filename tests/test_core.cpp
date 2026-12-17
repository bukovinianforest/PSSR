// Host contracts for the PSSR core: profiles and configuration, the reconstruction mapping (no read
// outside the rendered region), the dynamic resolution controller, the GPU pass against the mock
// citro3d (allocation failures, per-frame allocations, bindings, uniforms) and the PicaSharpen
// combiner arithmetic in two 8-bit models. Not a PICA emulator: see reference.h.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

#include "drs.h"
#include "pass.h"
#include "reference.h"
#include "target.h"

using namespace pssr;
namespace ref = pssr_reference;

static unsigned checks = 0, failures = 0;
static void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", what); }
}

static void testProfiles() {
    const uint16_t want[6][2] = {{240, 400}, {216, 360}, {192, 320}, {168, 280}, {144, 240}, {120, 200}};
    for (uint32_t i = 0; i < kProfileCount; ++i) {
        const Viewport vp = viewportForScale(kProfiles[i].scale);
        check(vp.w == want[i][0] && vp.h == want[i][1], "profile viewport");
        check(vp.screenWidth() == kProfiles[i].width && vp.screenHeight() == kProfiles[i].height, "profile screen size");
        check(vp.h * 3 == vp.w * 5, "profile aspect 5:3");
        check(nearestProfile(kProfiles[i].scale) == i, "nearest profile");
        check(pssr_profile_scale(i) == kProfiles[i].scale && !std::strcmp(pssr_profile_name(i), kProfiles[i].name),
              "public profile table");
    }
    check(pssr_profile_count() == kProfileCount && pssr_profile_name(99)[0] == 0, "profile count");
    check(viewportForScale(0.1f).w == 120 && viewportForScale(7.0f).native(), "scale clamped");
    check(viewportForScale(std::nanf("")).native(), "NaN scale is native");
    const Viewport odd = viewportForScale(0.85f);
    check(odd.h == 340 && odd.w == 204, "intermediate scale keeps 5:3");
    uint16_t w = 0, h = 0;
    pssr_size_for_scale(0.8f, &w, &h);
    check(w == 320 && h == 192, "size for scale");
    check(targetBytes(PSSR_COLOR_RGBA8, PSSR_DEPTH_24_STENCIL8) == 1048576u &&
          targetBytes(PSSR_COLOR_RGB565, PSSR_DEPTH_16) == 524288u &&
          targetBytes(PSSR_COLOR_RGBA8, PSSR_DEPTH_24) == 917504u, "target VRAM");
}

static void testConfig() {
    PssrConfig c;
    pssr_config_default(&c);
    check(!pssr_config_enabled(&c), "default disabled");
    check(pssr_config_set(&c, "upscaler", "sharpen") && c.upscaler == PSSR_UPSCALER_SHARPEN, "upscaler key");
    check(pssr_config_set(&c, "upscaler", "picasharpen") && c.upscaler == PSSR_UPSCALER_SHARPEN, "upscaler alias");
    check(pssr_config_set(&c, "resolution", "dynamic") && c.resolution == PSSR_RESOLUTION_DYNAMIC, "mode key");
    check(pssr_config_enabled(&c), "enabled");
    check(pssr_config_set(&c, "render_scale", "balanced") && c.render_scale == 0.70f, "profile name");
    check(pssr_config_set(&c, "render_scale", "0.80") && std::fabs(c.render_scale - 0.8f) < 1e-6f, "scale value");
    check(pssr_config_set(&c, "render_scale", "garbage") && std::fabs(c.render_scale - 0.8f) < 1e-6f, "garbage ignored");
    check(pssr_config_set(&c, "sharpen_axis", "vertical") && c.sharpen_axis == PSSR_AXIS_VERTICAL, "axis");
    check(pssr_config_set(&c, "drs_upscale_window_frames", "200") && c.drs.upscale_window_frames == 200, "u16 key");
    check(pssr_config_set(&c, "drs_upscale_window_frames", "-3") && c.drs.upscale_window_frames == 200, "negative ignored");
    check(pssr_config_set(&c, "cycle_frames", "120") && c.cycle_frames == 120, "cycle key");
    check(!pssr_config_set(&c, "fullscreen", "1"), "foreign key not consumed");
    check(!pssr_config_set(nullptr, "upscaler", "off") && !pssr_config_set(&c, nullptr, "x"), "null arguments");
    check(pssr_config_set(&c, "upscaler", "off") && !pssr_config_enabled(&c), "disable");
    PssrConfig bad;
    pssr_config_default(&bad);
    bad.render_scale = 3; bad.min_scale = 0.9f; bad.max_scale = 0.6f; bad.sharpness = -1;
    bad.drs.upscale_threshold_ms = 40; bad.drs.downscale_window_frames = 1;
    bad.upscaler = PssrUpscaler(17);
    check(!pssr_config_sanitize(&bad), "sanitize reports change");
    check(bad.render_scale == 1 && bad.min_scale == bad.max_scale && bad.sharpness == 0, "sanitize clamps");
    check(bad.upscaler == PSSR_UPSCALER_OFF, "sanitize enum");
    check(bad.drs.upscale_threshold_ms <= bad.drs.downscale_threshold_ms && bad.drs.downscale_window_frames == 3,
          "sanitize thresholds");
    PssrConfig good;
    pssr_config_default(&good);
    check(pssr_config_sanitize(&good), "defaults are valid");
    check(!std::strcmp(pssr_upscaler_name(PSSR_UPSCALER_SHARPEN), "sharpen") &&
          !std::strcmp(pssr_resolution_name(PSSR_RESOLUTION_DYNAMIC), "dynamic") &&
          !std::strcmp(pssr_reason_name(PSSR_REASON_GPU_HEADROOM), "gpu_headroom") &&
          !std::strcmp(pssr_bottleneck_name(PSSR_BOTTLENECK_CPU), "cpu") &&
          !std::strcmp(pssr_axis_name(PSSR_AXIS_DIAGONAL), "diagonal"), "names");
}

// Every sample, tap included, stays inside the rendered texels; first/last output pixels sample the
// first/last texel centre; interior taps are one texel away along the configured axis.
static void testMapping() {
    for (uint32_t p = 1; p < kProfileCount; ++p) {
        const Viewport vp = viewportForScale(kProfiles[p].scale);
        for (int axis = 0; axis < 3; ++axis)
            for (int taps = 0; taps < 2; ++taps) {
                const PresentUniforms u = presentUniforms(vp, taps != 0, Axis(axis));
                for (int v_axis = 0; v_axis < 2; ++v_axis) {
                    const int N = v_axis ? 400 : 240, n = v_axis ? vp.h : vp.w;
                    const bool tapped = taps && (v_axis ? axis != int(Axis::Vertical) : axis != int(Axis::Horizontal));
                    float min_c = 1e9f, max_c = -1e9f;
                    bool inside = true, interior_ok = true;
                    for (int x = 0; x < N; ++x) {
                        const TapCoords t = sampleCoords(u, v_axis != 0, x + 0.5f);
                        min_c = std::fmin(min_c, t.c); max_c = std::fmax(max_c, t.c);
                        for (float s : {t.c, t.a, t.b}) inside &= s >= 0.5f - 1e-4f && s <= n - 0.5f + 1e-4f;
                        if (tapped && t.c > 1.6f && t.c < n - 1.6f)
                            interior_ok &= std::fabs(t.b - t.c - 1) < 1e-3f && std::fabs(t.c - t.a - 1) < 1e-3f;
                        if (!tapped) interior_ok &= t.a == t.c && t.b == t.c;
                    }
                    check(inside, "no sample outside the rendered region");
                    check(interior_ok, "tap distance");
                    check(std::fabs(min_c - (0.5f + kEdgeEpsilonTexels)) < 0.02f &&
                          std::fabs(max_c - (n - 0.5f - kEdgeEpsilonTexels)) < 0.02f, "centre-aligned ends");
                }
            }
    }
    // Native size: the identity mapping of a 240x400 region in the 256x512 texture.
    const PresentUniforms n = presentUniforms(Viewport(), false, Axis::Diagonal);
    check(std::fabs(n.tcm[0] - 120.0f / 256) < 1e-3f && std::fabs(n.tcm[1] - 120.0f / 256) < 1e-3f &&
          std::fabs(n.tcm[2] - 200.0f / 512) < 1e-3f && std::fabs(n.tcm[3] - 200.0f / 512) < 1e-3f, "native mapping");
}

static PssrDrsParams defaultDrs() {
    PssrConfig c;
    pssr_config_default(&c);
    return c.drs;
}

static PssrFrameTiming timing(float gpu, float cpu, bool rep = true) {
    PssrFrameTiming t{};
    t.gpu_ms = gpu; t.cpu_ms = cpu; t.frame_ms = std::fmax(33.3f, std::fmax(gpu, cpu)); t.representative = rep;
    return t;
}

static void testDynamicResolution() {
    const PssrDrsParams p = defaultDrs();
    static DynamicResolution d, far, c, s, u, q, b;  // 12 KiB each: not on the stack
    d.configure(p, 0.6f, 1.0f, 1.0f);
    check(d.levelCount() == 5 && d.scale() == 1.0f && d.levelScale(4) == 0.6f, "ladder 1.0..0.6");
    // GPU-bound: 40 ms GPU, 20 ms CPU. Cooldown 60 frames since start, then one step (40 < 1.25*32).
    unsigned frames = 0;
    while (d.level() == 0 && frames < 500) { d.observe(timing(40, 20)); ++frames; }
    check(d.level() == 1 && frames <= 61, "GPU over budget: fast one-step downscale after the cooldown");
    check(d.lastReason() == PSSR_REASON_GPU_OVER_BUDGET && d.bottleneck() == PSSR_BOTTLENECK_GPU, "reason");
    far.configure(p, 0.6f, 1.0f, 1.0f);
    for (int i = 0; i < 61; ++i) far.observe(timing(45, 20));
    check(far.level() == 2, "two steps when the median exceeds 1.25x the threshold");
    // CPU-bound at the same GPU load: never lowers the resolution.
    c.configure(p, 0.6f, 1.0f, 1.0f);
    for (int i = 0; i < 1000; ++i) c.observe(timing(34, 45));
    check(c.level() == 0 && c.bottleneck() == PSSR_BOTTLENECK_CPU, "CPU bottleneck keeps the resolution");
    // Isolated spikes (1 in 8) and non-representative frames never steer.
    s.configure(p, 0.6f, 1.0f, 1.0f);
    for (int i = 0; i < 2000; ++i) s.observe(timing(i % 8 == 0 ? 60.0f : 24.0f, 15));
    for (int i = 0; i < 500; ++i) s.observe(timing(80, 10, false));
    check(s.level() == 0 && s.changes() == 0, "spikes and loading ignored");
    check(s.ignoredFrames() == 500, "ignored frames counted");
    PssrFrameTiming nan = timing(20, 10);
    nan.gpu_ms = std::nanf("");
    s.observe(nan);
    check(s.ignoredFrames() == 501, "non-finite sample ignored");
    // Headroom: after the cooldown and the 120-frame window, one level up per switch, slowly.
    u.configure(p, 0.6f, 1.0f, 0.6f);
    check(u.level() == 4, "start level");
    frames = 0;
    while (u.level() == 4 && frames < 1000) { u.observe(timing(12, 15)); ++frames; }
    check(u.level() == 3 && frames >= p.upscale_window_frames && frames < 200, "slow upscale");
    check(u.lastReason() == PSSR_REASON_GPU_HEADROOM, "upscale reason");
    // Prediction: 22 ms at 0.6 would be 22*(1+.75*(0.7^2/0.6^2-1)) = 28.9 <= 30: allowed; 24.5 ms -> 32.2: refused.
    q.configure(p, 0.6f, 1.0f, 0.6f);
    for (int i = 0; i < 1000; ++i) q.observe(timing(24.5f, 15));
    check(q.level() == 4, "upscale refused when predicted over target");
    // Ping-pong: an upscale undone within ten seconds doubles the next upscale window.
    b.configure(p, 0.6f, 1.0f, 0.9f);
    for (int i = 0; i < 300 && b.level() != 0; ++i) b.observe(timing(10, 10));
    check(b.level() == 0, "back to native");
    for (int i = 0; i < 200 && b.level() == 0; ++i) b.observe(timing(36, 10));
    check(b.level() == 1 && b.backoff() == 1, "back-off after ping-pong");
}

static C3D_RenderTarget display;

static void testPassContracts() {
    // Every allocation failure point of init cleans up.
    for (unsigned fail = 1; fail <= 4; ++fail) {
        mock_gpu::reset(fail);
        ReconstructionPass pass;
        check(!pass.init() && !pass.ready(), "init failure");
        pass.shutdown(); pass.shutdown();
        check(!mock_gpu::live, "init failure leaks nothing");
    }
    mock_gpu::reset();
    mock_gpu::fail_uniform = true;
    { ReconstructionPass pass; check(!pass.init(), "missing uniform fails"); pass.shutdown(); }
    check(!mock_gpu::live, "uniform failure leaks nothing");

    mock_gpu::reset();
    OffscreenTarget offscreen;
    check(offscreen.create(PSSR_COLOR_RGBA8, PSSR_DEPTH_24_STENCIL8), "offscreen create");
    check(mock_gpu::vram_used == 1048576u, "offscreen VRAM");
    ReconstructionPass pass;
    check(pass.init(), "pass init");
    const unsigned allocs = mock_gpu::allocs;
    for (unsigned frame = 0; frame < 120; ++frame) {
        const int mode = 1 + int(frame % 3);
        const unsigned reserved = (frame / 3) % 4;  // 0..3 stages kept for the caller
        const Viewport vp = viewportForScale(kProfiles[1 + frame % 5].scale);
        mock_gpu::binds.clear();
        offscreen.begin(0x102030FFu, 0, vp.w, vp.h);
        check(mock_gpu::viewport_w == vp.w && mock_gpu::viewport_h == vp.h, "offscreen viewport");
        check(mock_gpu::last_split_event < mock_gpu::last_clear_event, "split before the offscreen clear");
        check(offscreen.beginResolve(&display) && mock_gpu::target == &display, "resolve to display");
        check(!offscreen.beginResolve(&display), "one resolve per begin");
        bool fell = false;
        const unsigned first = pass.setup(offscreen.color(), vp, mode, 0.5f, Axis::Diagonal, reserved, &fell);
        pass.draw();
        const bool want_sharpen = mode == PSSR_UPSCALER_SHARPEN;
        const bool sharpen = want_sharpen && reserved <= kTevStages - kSharpenStages;
        check(first == (sharpen ? kSharpenStages : 1u), "first free stage");
        check(fell == (want_sharpen && !sharpen), "sharpen fallback when the caller needs the stages");
        check(mock_gpu::binds.size() == 3 && mock_gpu::binds[0].first == 0, "three units bound");
        check(mock_gpu::binds[0].second->data == offscreen.color().data, "unit 0 samples the scene");
        check(mock_gpu::binds[0].second->filter == (mode == PSSR_UPSCALER_NEAREST ? GPU_NEAREST : GPU_LINEAR), "filter");
        check((mock_gpu::binds[1].second->data == offscreen.color().data) == sharpen &&
              (mock_gpu::binds[2].second->data == offscreen.color().data) == sharpen, "tap units only when sharpening");
        check(offscreen.color().filter == GPU_NEAREST, "the scene texture's own filter is untouched");
        for (unsigned st = first; st < kTevStages; ++st)
            check(C3D_GetTexEnv(int(st))->src[0] == GPU_PREVIOUS && C3D_GetTexEnv(int(st))->func == GPU_REPLACE,
                  "free stages pass through");
        const PresentUniforms u = presentUniforms(vp, sharpen, Axis::Diagonal);
        check(!std::memcmp(mock_gpu::uniform[0], u.geo, sizeof(u.geo)) &&
              !std::memcmp(mock_gpu::uniform[1], u.tcm, sizeof(u.tcm)) &&
              !std::memcmp(mock_gpu::uniform[2], u.tap, sizeof(u.tap)), "uniforms");
        check(mock_gpu::allocs == allocs, "no allocation per frame");
    }
    check(mock_gpu::element_draws == 120 && mock_gpu::element_count == ReconstructionPass::kIndices, "one draw per pass");
    check(mock_gpu::clears.size() == 120 && mock_gpu::clears.back().color == 0x102030FFu, "offscreen clear colour");
    pass.shutdown();
    offscreen.release();
    check(!mock_gpu::live && mock_gpu::vram_used == 0, "shutdown releases everything");

    // Compact formats and clear-value packing.
    check(offscreen.create(PSSR_COLOR_RGB565, PSSR_DEPTH_16) && mock_gpu::vram_used == 524288u, "compact target");
    offscreen.begin(0xFF8040FFu, 0, 240, 400);
    check(mock_gpu::clears.back().color == ((0x1Fu << 11) | (0x20u << 5) | 0x08u), "RGB565 clear packing");
    offscreen.release();
    check(packClearColor(GPU_RB_RGB8, 0x11223344u) == 0x112233u && packClearColor(GPU_RB_RGBA8, 0x11223344u) == 0x11223344u,
          "clear packing");
    // Sharing: never freed, wrong size rejected.
    C3D_Tex wrong{};
    wrong.data = &wrong; wrong.width = 256; wrong.height = 256;
    C3D_RenderTarget shared_target{};
    shared_target.frameBuf.depthBuf = &wrong;
    check(!offscreen.share(&shared_target, &wrong) && !offscreen.ready(), "shared size checked");
    C3D_Tex right = wrong;
    right.height = 512;
    check(offscreen.share(&shared_target, &right) && offscreen.ready() && !offscreen.owned(), "shared target");
    offscreen.release();
    check(!mock_gpu::live, "shared target never freed");
}

// PicaSharpen arithmetic: flat areas exact for every strength in the integer model; against the
// real-valued unsharp mask clamp(C + k (C - (A + B) / 2)) within the stated 8-bit bound.
static void testSharpenArithmetic() {
    std::mt19937 rng(12345);
    for (float k : {0.0f, 0.2f, 0.35f, 0.5f, 0.75f, 1.0f}) {
        configureSharpenTev(k);
        const double kq = std::floor(k * 255 + 0.5) / 255;
        for (auto model : {ref::Model::Float, ref::Model::Integer}) {
            // Flat areas: exact with a 128 ADD_SIGNED bias (integer model). With a 0.5 bias (float
            // combiner) the complemented sum lands on 127.5 codes, a rounding tie: at most one code off.
            int flat_err = 0;
            for (int x = 0; x < 256; ++x) {
                const ref::RGB c{x, x, 255 - x};
                const ref::RGB r = ref::evaluate(c, c, c, model);
                for (int ch = 0; ch < 3; ++ch) flat_err = std::max(flat_err, std::abs(r[ch] - c[ch]));
            }
            check(model == ref::Model::Integer ? flat_err == 0 : flat_err <= 1, "flat areas");
            double max_err = 0;
            for (int i = 0; i < 20000; ++i) {
                ref::RGB a, b, c;
                for (int ch = 0; ch < 3; ++ch) { a[ch] = rng() % 256; b[ch] = rng() % 256; c[ch] = rng() % 256; }
                const ref::RGB r = ref::evaluate(c, a, b, model);
                for (int ch = 0; ch < 3; ++ch) {
                    const double ideal = std::fmin(255, std::fmax(0, c[ch] + kq * (c[ch] - (a[ch] + b[ch]) / 2.0)));
                    max_err = std::fmax(max_err, std::fabs(r[ch] - ideal));
                }
            }
            check(max_err <= 2.51, "sharpen within 2.5 codes of the ideal");
            std::printf("sharpen k=%.2f model=%s max_error=%.3f codes\n", k,
                        model == ref::Model::Float ? "float" : "integer", max_err);
        }
    }
    configureCopyTev();
    for (auto model : {ref::Model::Float, ref::Model::Integer}) {
        bool exact = true;
        for (int x = 0; x < 256; ++x) {
            const ref::RGB c{x, 255 - x, (x * 7) & 255};
            exact &= ref::evaluate(c, c, c, model) == c;
        }
        check(exact, "copy program is exact");
    }
}

// Whole pass on a synthetic scene: no magenta (outside) reads for any profile/mode/axis.
static void testNoOutsideReads() {
    mock_gpu::reset();
    OffscreenTarget offscreen;
    ReconstructionPass pass;
    check(offscreen.create(PSSR_COLOR_RGBA8, PSSR_DEPTH_24_STENCIL8) && pass.init(), "init");
    for (uint32_t p = 1; p < kProfileCount; ++p) {
        const Viewport vp = viewportForScale(kProfiles[p].scale);
        ref::Scene s;
        s.w = vp.w; s.h = vp.h;
        s.texels.resize(size_t(s.w) * s.h);
        for (int v = 0; v < s.h; ++v)
            for (int u = 0; u < s.w; ++u) s.texels[size_t(v) * s.w + u] = {(u * 7) & 255, (v * 5) & 255, ((u ^ v) & 1) * 255};
        for (int m = 1; m <= 3; ++m)
            for (int axis = 0; axis < 3; ++axis) {
                mock_gpu::binds.clear();
                offscreen.begin(0, 0, vp.w, vp.h);
                offscreen.beginResolve(&display);
                const bool sharpen = m == PSSR_UPSCALER_SHARPEN;
                pass.setup(offscreen.color(), vp, m, 1.0f, Axis(axis), 0, nullptr);
                pass.draw();
                const auto out = ref::reconstruct(s, presentUniforms(vp, sharpen, Axis(axis)),
                                                  m == PSSR_UPSCALER_NEAREST, ref::Model::Float);
                check(out.outside_reads == 0, "no read outside the rendered region");
            }
    }
    pass.shutdown();
    offscreen.release();
    check(!mock_gpu::live, "released");
}

int main() {
    testProfiles();
    testConfig();
    testMapping();
    testDynamicResolution();
    testPassContracts();
    testSharpenArithmetic();
    testNoOutsideReads();
    std::printf("pssr core: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
