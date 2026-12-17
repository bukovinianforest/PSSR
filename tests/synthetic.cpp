// Host synthetic comparison for PSSR (not a PICA measurement): renders an analytic test card and a
// band-limited scene at the native 400x240 (ground truth) and at each profile's resolution (point-sampled
// at pixel centres, as the rasterizer does without anti-aliasing), reconstructs them with the TEV state the
// real pass configures (mock citro3d + reference.h, float combiner model) and writes PPM images and CSVs.
// usage: pssr_synthetic <output dir>
#include <cmath>
#include <cstdio>
#include <string>

#include "pass.h"
#include "pssr/pssr.h"
#include "target.h"
#include "reference.h"

using namespace pssr;
namespace ref = pssr_reference;

// Test card, screen orientation x in [0,400), y in [0,240): eight 100x120 tiles.
static ref::RGB card(double x, double y) {
    const int tile = int(x / 100) + 4 * int(y / 120);
    const double lx = std::fmod(x, 100.0), ly = std::fmod(y, 120.0);
    auto grey = [](double v) { const int g = int(std::lround(std::fmin(255, std::fmax(0, v)))); return ref::RGB{g, g, g}; };
    switch (tile) {
        case 0:  // smooth gradients: horizontal colour ramp over a vertical grey ramp
            return {int(lx * 2.55), int(ly * 2.125), int(255 - lx * 2.55)};
        case 1: {  // one-pixel lines through the tile centre at 0..165 degrees
            const double cx = 50, cy = 60;
            for (int a = 0; a < 12; ++a) {
                const double t = a * M_PI / 12, d = std::fabs((lx - cx) * std::sin(t) - (ly - cy) * std::cos(t));
                if (d < 0.5) return {20, 20, 20};
            }
            return {200, 200, 200};
        }
        case 2: {  // checkerboards of 1, 2, 4 and 8 pixel cells
            const int cell = 1 << int(ly / 30);
            return ((int(lx) / cell + int(ly) / cell) & 1) ? ref::RGB{230, 230, 230} : ref::RGB{25, 25, 25};
        }
        case 3: {  // high-contrast disc and diagonal edge
            if ((lx - 50) * (lx - 50) + (ly - 40) * (ly - 40) < 30 * 30) return {240, 200, 40};
            return ly > 70 + 0.4 * lx ? ref::RGB{10, 10, 40} : ref::RGB{180, 180, 200};
        }
        case 4: {  // zone plate
            const double r2 = (lx - 50) * (lx - 50) + (ly - 60) * (ly - 60);
            return grey(128 + 127 * std::cos(r2 * 0.012));
        }
        case 5:  // one-pixel dots every three pixels, alternating colours
            if (int(lx) % 3 == 1 && int(ly) % 3 == 1) return (int(lx) / 3 + int(ly) / 3) & 1 ? ref::RGB{250, 60, 60} : ref::RGB{60, 250, 60};
            return {40, 40, 50};
        case 6: {  // vertical bars of width 1, 2 and 3 (glyph-like strokes)
            const int band = int(ly / 40), w = band + 1;
            return (int(lx) / w) & 1 ? ref::RGB{235, 225, 200} : ref::RGB{45, 35, 30};
        }
        default: {  // chroma detail: 2-pixel R/G/B stripes
            const int k = (int(lx) / 2) % 3;
            return k == 0 ? ref::RGB{220, 40, 40} : k == 1 ? ref::RGB{40, 200, 40} : ref::RGB{40, 60, 230};
        }
    }
}

// Band-limited "natural" scene: 48 random sinusoids up to 0.22 cycles per native pixel, below the Nyquist
// limit of every profile (0.25 at Ultra Performance). Errors here are reconstruction loss, not aliasing.
struct Wave { double fx, fy, phase, amp[3]; };
static Wave g_waves[48];
static void initWaves() {
    uint32_t r = 0x1234567u;
    auto rnd = [&]() { r = r * 1664525u + 1013904223u; return (r >> 8) / double(1u << 24); };
    for (auto& w : g_waves) {
        const double f = 0.01 + 0.21 * rnd(), a = 2 * M_PI * rnd();
        w.fx = f * std::cos(a); w.fy = f * std::sin(a); w.phase = 2 * M_PI * rnd();
        for (double& m : w.amp) m = 9 + 9 * rnd();
    }
}
static ref::RGB natural(double x, double y) {
    double c[3] = {128, 118, 108};
    for (const auto& w : g_waves) {
        const double s = std::sin(2 * M_PI * (w.fx * x + w.fy * y) + w.phase);
        for (int k = 0; k < 3; ++k) c[k] += w.amp[k] * s * 0.55;
    }
    ref::RGB o;
    for (int k = 0; k < 3; ++k) o[k] = int(std::lround(std::fmin(255, std::fmax(0, c[k]))));
    return o;
}

static void writePpm(const std::string& path, const ref::Output& o) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n400 240\n255\n");
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < 400; ++x) {
            const auto& p = const_cast<ref::Output&>(o).at(y, x);
            const unsigned char b[3] = {(unsigned char)p[0], (unsigned char)p[1], (unsigned char)p[2]};
            std::fwrite(b, 1, 3, f);
        }
    std::fclose(f);
}

static double psnr(const ref::Output& a, const ref::Output& b, int tile) {
    double se = 0;
    unsigned n = 0;
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < 400; ++x) {
            if (tile >= 0 && (x / 100 + 4 * (y / 120)) != tile) continue;
            const auto& p = const_cast<ref::Output&>(a).at(y, x);
            const auto& q = const_cast<ref::Output&>(b).at(y, x);
            for (int c = 0; c < 3; ++c) { const double d = p[c] - q[c]; se += d * d; ++n; }
        }
    const double mse = se / n;
    return mse <= 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 / mse);
}

// Edge-aware research (not a TEV program): the upper bound of a contrast-adaptive sharpen from the same three
// bilinear samples, computed in double precision. k_eff = k_max * max(0, 1 - gain * |luma(C - blur)|), so strong
// edges get less overshoot than flat detail. The PICA TEV has no per-pixel min/max or abs; this measures whether
// such a program would be worth building before spending TEV stages on it.
static ref::Output adaptive(const ref::Scene& s, const pssr::PresentUniforms& uni, double kmax, double gain) {
    ref::Output o;
    for (int ov = 0; ov < 400; ++ov) {
        const auto cv = pssr::sampleCoords(uni, true, ov + 0.5f);
        for (int ou = 0; ou < 240; ++ou) {
            const auto cu = pssr::sampleCoords(uni, false, ou + 0.5f);
            const ref::RGB c = ref::bilinear(s, cu.c, cv.c, &o.outside_reads);
            const ref::RGB a = ref::bilinear(s, cu.a, cv.a, &o.outside_reads);
            const ref::RGB b = ref::bilinear(s, cu.b, cv.b, &o.outside_reads);
            double d[3];
            for (int k = 0; k < 3; ++k) d[k] = c[k] - 0.5 * (a[k] + b[k]);
            const double luma = std::fabs(0.299 * d[0] + 0.587 * d[1] + 0.114 * d[2]) / 255.0;
            const double keff = kmax * std::max(0.0, 1.0 - gain * luma);
            ref::RGB r;
            for (int k = 0; k < 3; ++k) r[k] = ref::clamp255(int(std::lround(c[k] + keff * d[k])));
            o.at(ou, ov) = r;
        }
    }
    return o;
}

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: %s <output dir>\n", argv[0]); return 2; }
    const std::string dir = argv[1];
    initWaves();
    ref::Output truth, truth_natural;
    for (int y = 0; y < 240; ++y)
        for (int x = 0; x < 400; ++x) {
            truth.at(y, x) = card(x + 0.5, y + 0.5);
            truth_natural.at(y, x) = natural(x + 0.5, y + 0.5);
        }
    writePpm(dir + "/native.ppm", truth);
    writePpm(dir + "/natural_native.ppm", truth_natural);

    mock_gpu::reset();
    OffscreenTarget offscreen;
    ReconstructionPass pass;
    if (!offscreen.create(PSSR_COLOR_RGBA8, PSSR_DEPTH_24_STENCIL8) || !pass.init()) return 1;
    C3D_RenderTarget display;
    FILE* csv = std::fopen((dir + "/synthetic_metrics.csv").c_str(), "w");
    if (!csv) return 1;
    std::fprintf(csv, "profile,scale,width,height,mode,axis,sharpness,psnr_all,psnr_gradient,psnr_lines,psnr_checker,"
                      "psnr_edges,psnr_zoneplate,psnr_dots,psnr_bars,psnr_chroma,outside_reads,psnr_natural\n");
    struct Variant { PssrUpscaler mode; Axis axis; float k; };
    const Variant variants[] = {
        {PSSR_UPSCALER_NEAREST, Axis::Diagonal, 0},      {PSSR_UPSCALER_BILINEAR, Axis::Diagonal, 0},
        {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, .1f}, {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, .15f},
        {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, .2f}, {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, .25f},
        {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, .35f},
        {PSSR_UPSCALER_SHARPEN, Axis::Horizontal, .2f}, {PSSR_UPSCALER_SHARPEN, Axis::Vertical, .2f},
        {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, .5f}, {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, .75f},
        {PSSR_UPSCALER_SHARPEN, Axis::Diagonal, 1.f}, {PSSR_UPSCALER_SHARPEN, Axis::Horizontal, .35f},
        {PSSR_UPSCALER_SHARPEN, Axis::Vertical, .35f}, {PSSR_UPSCALER_SHARPEN, Axis::Horizontal, .5f},
        {PSSR_UPSCALER_SHARPEN, Axis::Vertical, .5f},
    };
    FILE* adaptive_csv = std::fopen((dir + "/adaptive_metrics.csv").c_str(), "w");
    if (!adaptive_csv) return 1;
    std::fprintf(adaptive_csv, "profile,scale,k_max,gain,psnr_all,psnr_natural,outside_reads\n");
    struct Adaptive { double kmax, gain; };
    const Adaptive adaptive_variants[] = {{.2, 0}, {.35, 4}, {.5, 4}, {.5, 8}, {.75, 8}, {.75, 16}, {1, 16}};
    for (uint32_t p = 1; p < kProfileCount; ++p) {
        const Viewport vp = viewportForScale(kProfiles[p].scale);
        ref::Scene s;
        s.w = vp.w; s.h = vp.h;
        s.texels.resize(size_t(s.w) * s.h);
        ref::Scene sn = s;
        const int W = vp.screenWidth(), H = vp.screenHeight();
        for (int j = 0; j < H; ++j)
            for (int i = 0; i < W; ++i) {  // texel (u = screen row, v = screen column)
                s.texels[size_t(i) * s.w + j] = card((i + 0.5) * 400.0 / W, (j + 0.5) * 240.0 / H);
                sn.texels[size_t(i) * s.w + j] = natural((i + 0.5) * 400.0 / W, (j + 0.5) * 240.0 / H);
            }
        for (const Variant& v : variants) {
            mock_gpu::binds.clear();
            offscreen.begin(0, 0, vp.w, vp.h);
            offscreen.beginResolve(&display);
            pass.setup(offscreen.color(), vp, v.mode, v.k, v.axis, 0, nullptr);
            pass.draw();
            const bool sharpen = v.mode == PSSR_UPSCALER_SHARPEN;
            const ref::Output out = ref::reconstruct(s, presentUniforms(vp, sharpen, v.axis),
                                                     v.mode == PSSR_UPSCALER_NEAREST, ref::Model::Float);
            std::fprintf(csv, "%s,%.2f,%d,%d,%s,%s,%.2f,%.3f", kProfiles[p].name, kProfiles[p].scale, W, H,
                         pssr_upscaler_name(v.mode), sharpen ? pssr_axis_name(PssrSharpenAxis(v.axis)) : "", sharpen ? v.k : 0.0f, psnr(truth, out, -1));
            for (int t = 0; t < 8; ++t) std::fprintf(csv, ",%.3f", psnr(truth, out, t));
            const ref::Output nat = ref::reconstruct(sn, presentUniforms(vp, sharpen, v.axis),
                                                     v.mode == PSSR_UPSCALER_NEAREST, ref::Model::Float);
            std::fprintf(csv, ",%u,%.3f\n", out.outside_reads + nat.outside_reads, psnr(truth_natural, nat, -1));
            char name[128];
            std::snprintf(name, sizeof(name), "/%s_%s%s%s_k%03d.ppm", kProfiles[p].name, pssr_upscaler_name(v.mode),
                          sharpen ? "_" : "", sharpen ? pssr_axis_name(PssrSharpenAxis(v.axis)) : "", int(std::lround(v.k * 100)));
            writePpm(dir + name, out);
            writePpm(dir + "/natural_" + (name + 1), nat);
        }
        for (const Adaptive& a : adaptive_variants) {
            const PresentUniforms uni = presentUniforms(vp, true, Axis::Diagonal);
            const ref::Output out = adaptive(s, uni, a.kmax, a.gain), nat = adaptive(sn, uni, a.kmax, a.gain);
            std::fprintf(adaptive_csv, "%s,%.2f,%.2f,%.1f,%.3f,%.3f,%u\n", kProfiles[p].name, kProfiles[p].scale, a.kmax, a.gain,
                         psnr(truth, out, -1), psnr(truth_natural, nat, -1), out.outside_reads + nat.outside_reads);
        }
    }
    std::fclose(adaptive_csv);
    std::fclose(csv);
    pass.shutdown();
    offscreen.release();
    std::printf("synthetic: %u profiles x %zu variants written to %s\n", kProfileCount - 1,
                sizeof(variants) / sizeof(variants[0]), dir.c_str());
    return 0;
}
