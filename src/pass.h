// GPU reconstruction pass (citro3d 1.7, PICA200). One draw call: a 4x4-vertex grid (18 triangles)
// covering the 240x400 top-screen target, sampling the low-resolution world with texture units 0-2
// and combining in the TEV. No readback, no intermediate texture, no allocation per frame.
#pragma once

#include <citro3d.h>
#include <cstdint>

#include "core.h"

namespace pssr {

// PicaSharpen combiners (4 of the 6 TEV stages; stages 4-5 pass through). With taps A = tex1,
// B = tex2 and the centre C = tex0, all bilinear:
//   S0  Blur = lerp(B, A, 128/255)                    INTERPOLATE(TEX1, TEX2, CONST)
//   S1  Bk   = lerp(C, Blur, k)                       INTERPOLATE(PREV, TEX0, CONST k)
//   S2  F    = Bk + (1 - C) - 1/2                     ADD_SIGNED(PREV, 1-TEX0)   = 1/2 - k (C - Blur)
//   S3  R    = C + (1 - F) - 1/2                      ADD_SIGNED(TEX0, 1-PREV)   = C + k (C - Blur)
// The two complemented ADD_SIGNED stages keep the signed high-pass in the unsigned 8-bit combiner
// (offset by 1/2) and cancel the offset in both 128-centred integer and 0.5-centred float combiner
// models; flat areas are reproduced exactly (integer model). Alpha = 1. See docs/ARCHITECTURE.md.
void configureSharpenTev(float strength);
// Nearest/Bilinear: stage 0 copies texture 0 (alpha 1), stages 1-5 pass through.
void configureCopyTev();

class ReconstructionPass {
public:
    bool init();
    void shutdown();  // the caller waits for GPU idle first
    bool ready() const { return dvlb_ != nullptr; }
    // Sets up the reconstruction of `scene` (world in texels [0,vp.w) x [0,vp.h)) on the current target
    // (the display, bound with its full viewport): program, uniforms, fixed-function state, texture
    // units and TEV. Returns the first TEV stage left for the caller (1, or 4 with sharpening), 0 when
    // the pass is unavailable. Sharpening needs 4 stages: when fewer than `reserved_stages` would stay
    // free, it draws Bilinear and sets *sharpen_fell_back.
    unsigned setup(const C3D_Tex& scene, Viewport vp, int upscaler, float sharpness, Axis axis,
                   unsigned reserved_stages, bool* sharpen_fell_back);
    void draw();  // one C3D_DrawElements

    static constexpr unsigned kVertices = 16, kIndices = 54, kTriangles = 18;

private:
    C3D_Tex linear_{}, nearest_{}, dummy_{};  // linear_/nearest_: views of the caller's texture
    DVLB_s* dvlb_ = nullptr;
    shaderProgram_s program_{};
    int loc_geo_ = -1, loc_tcm_ = -1, loc_tap_ = -1;
    float* vertices_ = nullptr;   // linear memory, kVertices x float4
    uint8_t* indices_ = nullptr;  // linear memory, kIndices
};

}  // namespace pssr
