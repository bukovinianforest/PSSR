// Host-buildable core: profiles, viewport mapping, reconstruction-pass uniforms. No SDK calls.
#pragma once

#include <cstdint>
#include <cstring>

namespace pssr {

// False for +-inf and NaN. Tests the exponent bits, so it survives -ffast-math (where std::isfinite
// may fold to true).
inline bool isFinite(float x) {
    uint32_t u;
    std::memcpy(&u, &x, sizeof(u));
    return (u & 0x7F800000u) != 0x7F800000u;
}

struct Profile {
    const char* name;
    float scale;
    uint16_t width, height;  // screen orientation
};
constexpr uint32_t kProfileCount = 6;
extern const Profile kProfiles[kProfileCount];

constexpr float kMinScale = 0.5f;
constexpr float kMaxScale = 1.0f;
constexpr uint16_t kTargetTexWidth = 256, kTargetTexHeight = 512;  // tilted offscreen texture

float clampScale(float s);

// World viewport in the tilted framebuffer: w along the 240-pixel axis (texture u), h along the
// 400-pixel axis (texture v). Native = 240x400.
struct Viewport {
    uint16_t w = 240, h = 400;
    bool native() const { return w >= 240 && h >= 400; }
    uint16_t screenWidth() const { return h; }
    uint16_t screenHeight() const { return w; }
};

// Screen width = round(400 s), height = round(width * 3 / 5): 5:3 for every profile.
Viewport viewportForScale(float scale);
// Index of the profile whose scale is nearest (ties to the higher scale).
uint32_t nearestProfile(float scale);

// Reconstruction vertex shader uniforms (shaders/pssr_reconstruct.v.pica).
struct PresentUniforms {
    float geo[4];  // inner-line inset (clip units, u and v axis), outer tap mask (u, v)
    float tcm[4];  // tc0.u = tcm[0] + x * tcm[1], tc0.v = tcm[2] + y * tcm[3]
    float tap[4];  // tap offset in normalised texture units (u, v); taps = tc0 -/+ tap * mask
};
// Source window inset from the active region's edge texel centres, in texels. Keeps every bilinear
// footprint inside the rendered region despite interpolation rounding.
constexpr float kEdgeEpsilonTexels = 1.0f / 32.0f;
// Axis selector for presentUniforms (values of PssrSharpenAxis).
enum class Axis : uint8_t { Horizontal = 0, Vertical = 1, Diagonal = 2 };
// Maps the 240x400 output pixel centres onto the centres of the vp.w x vp.h source texels (centre
// aligned: the first and last output pixel sample the first and last texel). taps: sharpening taps one
// source texel away along `axis`; within one source texel of every edge the outward tap is pulled in
// linearly so no tap leaves the rendered region (the 4x4 vertex grid has its inner lines there).
PresentUniforms presentUniforms(Viewport vp, bool taps, Axis axis);
// The same mapping evaluated on the CPU (tests, documentation): source texel coordinate (u or v axis,
// texel units) sampled by tc0, tc1, tc2 at output pixel centre x (0.5 .. 239.5 / 399.5).
struct TapCoords { float c, a, b; };
TapCoords sampleCoords(const PresentUniforms& u, bool v_axis, float out_pixel_centre);

// The PICA200 has six TEV combiner stages; PicaSharpen uses four.
constexpr unsigned kTevStages = 6;
constexpr unsigned kSharpenStages = 4;

// VRAM of the offscreen target for a colour/depth format pair (values of PssrColorFormat/PssrDepthFormat).
uint32_t targetBytes(int color_format, int depth_format);

}  // namespace pssr
