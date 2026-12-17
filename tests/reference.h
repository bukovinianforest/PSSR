#pragma once
// Host reference for the PSSR reconstruction pass: interprets the TEV state the real pass configured
// (mock_gpu records it) and models PICA200 texture sampling. Two combiner arithmetic models bracket the
// hardware: Float = Azahar's accelerated shader generator (round to 8 bits after each stage, ADD_SIGNED
// subtracts 0.5); Integer = 8-bit integer combiner (INTERPOLATE (a*c + b*(255-c))/255 truncated,
// ADD_SIGNED subtracts 128). Neither is a physical PICA measurement.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <vector>
#include <citro3d.h>
#include "core.h"

namespace pssr_reference {
using RGB = std::array<int, 3>;  // 8-bit codes

enum class Model { Float, Integer };

inline int clamp255(int x) { return x < 0 ? 0 : (x > 255 ? 255 : x); }
inline int roundByte(double x) { x = x < 0 ? 0 : (x > 1 ? 1 : x); return int(std::floor(x * 255.0 + 0.5)); }

// One evaluation of the six configured stages (RGB only) with texture inputs t0..t2.
inline RGB evaluate(const RGB& t0, const RGB& t1, const RGB& t2, Model model) {
    RGB prev{0, 0, 0};
    for (int stage = 0; stage < 6; ++stage) {
        const C3D_TexEnv& e = *C3D_GetTexEnv(stage);
        int a[3][3]{};
        for (int j = 0; j < 3; ++j) {
            for (int c = 0; c < 3; ++c) {
                const int s = e.src[j];
                a[j][c] = s == GPU_TEXTURE0 ? t0[c] : s == GPU_TEXTURE1 ? t1[c] : s == GPU_TEXTURE2 ? t2[c]
                        : s == GPU_PREVIOUS ? prev[c] : s == GPU_CONSTANT ? int((e.color >> (8 * c)) & 255) : 0;
            }
            if (e.op[j] == GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR) for (int& x : a[j]) x = 255 - x;
            const int k = e.op[j] == GPU_TEVOP_RGB_SRC_R ? 0 : e.op[j] == GPU_TEVOP_RGB_SRC_G ? 1
                        : e.op[j] == GPU_TEVOP_RGB_SRC_B ? 2 : -1;
            if (k >= 0) { const int x = a[j][k]; a[j][0] = a[j][1] = a[j][2] = x; }
        }
        RGB out{};
        for (int c = 0; c < 3; ++c) {
            const int x = a[0][c], y = a[1][c], z = a[2][c];
            if (model == Model::Integer) {
                int v = 0;
                switch (e.func) {
                    case GPU_REPLACE: v = x; break;
                    case GPU_INTERPOLATE: v = (x * z + y * (255 - z)) / 255; break;
                    case GPU_ADD_SIGNED: v = x + y - 128; break;
                    case GPU_MODULATE: v = x * y / 255; break;
                    case GPU_SUBTRACT: v = x - y; break;
                    case GPU_MULTIPLY_ADD: v = x * y / 255 + z; break;
                    default: assert(false);
                }
                out[c] = clamp255(v);
            } else {
                const double fx = x / 255.0, fy = y / 255.0, fz = z / 255.0;
                double v = 0;
                switch (e.func) {
                    case GPU_REPLACE: v = fx; break;
                    case GPU_INTERPOLATE: v = fx * fz + fy * (1 - fz); break;
                    case GPU_ADD_SIGNED: v = fx + fy - 0.5; break;
                    case GPU_MODULATE: v = fx * fy; break;
                    case GPU_SUBTRACT: v = fx - fy; break;
                    case GPU_MULTIPLY_ADD: v = fx * fy + fz; break;
                    default: assert(false);
                }
                out[c] = roundByte(v);
            }
        }
        prev = out;
    }
    return prev;
}

// Low-resolution scene in the tilted texture layout: texel (u, v), u < w (240 axis), v < h (400 axis).
// Texels outside [0,w) x [0,h) hold the clear colour, as the padded 256x512 target does.
struct Scene {
    int w = 0, h = 0;
    RGB clear{255, 0, 255};  // magenta: any read outside the region shows up in the output
    std::vector<RGB> texels;  // w * h
    RGB texel(int u, int v) const {
        if (u < 0) u = 0;  // clamp to edge of the 256x512 texture
        if (v < 0) v = 0;
        if (u >= w || v >= h) return clear;
        return texels[size_t(v) * size_t(w) + size_t(u)];
    }
};
// Bilinear sample at texel coordinates (texel centres at +0.5); result rounded to 8 bits.
// `outside` counts reads with non-zero weight on a texel outside the rendered region.
inline RGB bilinear(const Scene& s, double cu, double cv, unsigned* outside = nullptr) {
    const double fu = cu - 0.5, fv = cv - 0.5;
    const int u0 = int(std::floor(fu)), v0 = int(std::floor(fv));
    const double wu = fu - u0, wv = fv - v0;
    double acc[3] = {};
    for (int dv = 0; dv < 2; ++dv)
        for (int du = 0; du < 2; ++du) {
            const double wgt = (du ? wu : 1 - wu) * (dv ? wv : 1 - wv);
            if (wgt <= 0) continue;
            const int u = u0 + du, v = v0 + dv;
            if (outside && (u >= s.w || v >= s.h || u < 0 || v < 0) && wgt > 1e-9) ++*outside;
            const RGB t = s.texel(u, v);
            for (int c = 0; c < 3; ++c) acc[c] += wgt * t[c];
        }
    return {int(std::floor(acc[0] + 0.5)), int(std::floor(acc[1] + 0.5)), int(std::floor(acc[2] + 0.5))};
}
inline RGB nearest(const Scene& s, double cu, double cv, unsigned* outside = nullptr) {
    const int u = int(std::floor(cu)), v = int(std::floor(cv));
    if (outside && (u >= s.w || v >= s.h || u < 0 || v < 0)) ++*outside;
    return s.texel(u, v);
}

// Output image 240 (u) x 400 (v) from the configured TEV state and the pass uniforms.
struct Output {
    std::vector<RGB> px = std::vector<RGB>(240 * 400);
    unsigned outside_reads = 0;
    RGB& at(int u, int v) { return px[size_t(v) * 240 + size_t(u)]; }
};
inline Output reconstruct(const Scene& s, const pssr::PresentUniforms& uni, bool nearest_filter,
                          Model model) {
    Output o;
    for (int ov = 0; ov < 400; ++ov) {
        const auto cv = pssr::sampleCoords(uni, true, ov + 0.5f);
        for (int ou = 0; ou < 240; ++ou) {
            const auto cu = pssr::sampleCoords(uni, false, ou + 0.5f);
            unsigned* out = &o.outside_reads;
            const RGB c = nearest_filter ? nearest(s, cu.c, cv.c, out) : bilinear(s, cu.c, cv.c, out);
            RGB a = c, b = c;
            if (C3D_GetTexEnv(0)->src[0] == GPU_TEXTURE1) {  // sharpen program: taps are sampled
                a = bilinear(s, cu.a, cv.a, out);
                b = bilinear(s, cu.b, cv.b, out);
            }
            o.at(ou, ov) = evaluate(c, a, b, model);
        }
    }
    return o;
}

}  // namespace pssr_reference
