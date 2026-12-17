#include "pass.h"

#include <cstring>

#include "pssr/pssr.h"
#include "pssr_reconstruct_shbin.h"

namespace pssr {

void configureSharpenTev(float strength) {
    const float k = strength < 0 ? 0.0f : (strength > 1 ? 1.0f : strength);
    const uint32_t kb = uint32_t(k * 255.0f + 0.5f);
    for (int i = 0; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE1, GPU_TEXTURE2, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
    C3D_TexEnvColor(e, 0xFF808080u);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
    e = C3D_GetTexEnv(1);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_TEXTURE0, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
    C3D_TexEnvColor(e, 0xFF000000u | kb | (kb << 8) | (kb << 16));
    e = C3D_GetTexEnv(2);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_TEXTURE0);
    C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_ADD_SIGNED);
    e = C3D_GetTexEnv(3);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE0, GPU_PREVIOUS);
    C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_ADD_SIGNED);
}

void configureCopyTev() {
    for (int i = 0; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE0);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvColor(e, 0xFFFFFFFFu);
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
}

bool ReconstructionPass::init() {
    if (dvlb_) return true;
    if (!C3D_TexInit(&dummy_, 8, 8, GPU_L8)) { dummy_ = {}; return false; }
    std::memset(dummy_.data, 0, 8 * 8);
    C3D_TexSetFilter(&dummy_, GPU_NEAREST, GPU_NEAREST);
    C3D_TexFlush(&dummy_);
    vertices_ = static_cast<float*>(linearAlloc(kVertices * 4 * sizeof(float)));
    indices_ = vertices_ ? static_cast<uint8_t*>(linearAlloc(kIndices)) : nullptr;
    dvlb_ = indices_ ? DVLB_ParseFile((u32*)pssr_reconstruct_shbin, pssr_reconstruct_shbin_size) : nullptr;
    if (!dvlb_) { shutdown(); return false; }
    shaderProgramInit(&program_);
    shaderProgramSetVsh(&program_, &dvlb_->DVLE[0]);
    loc_geo_ = shaderInstanceGetUniformLocation(program_.vertexShader, "geo");
    loc_tcm_ = shaderInstanceGetUniformLocation(program_.vertexShader, "tcm");
    loc_tap_ = shaderInstanceGetUniformLocation(program_.vertexShader, "tap");
    if (loc_geo_ < 0 || loc_tcm_ < 0 || loc_tap_ < 0) { shutdown(); return false; }
    // Grid line i (0..3) per axis: outer edge, inner line, inner line, outer edge.
    auto side = [](int i) { return i < 2 ? -1.0f : 1.0f; };
    auto inner = [](int i) { return (i == 1 || i == 2) ? 1.0f : 0.0f; };
    for (int iv = 0; iv < 4; ++iv)
        for (int iu = 0; iu < 4; ++iu) {
            float* v = vertices_ + 4 * (iv * 4 + iu);
            v[0] = side(iu); v[1] = side(iv); v[2] = inner(iu); v[3] = inner(iv);
        }
    unsigned n = 0;
    for (int iv = 0; iv < 3; ++iv)
        for (int iu = 0; iu < 3; ++iu) {
            const uint8_t a = uint8_t(iv * 4 + iu), b = uint8_t(a + 1), c = uint8_t(a + 4), d = uint8_t(a + 5);
            const uint8_t tri[6] = {a, b, d, a, d, c};
            for (uint8_t x : tri) indices_[n++] = x;
        }
    GSPGPU_FlushDataCache(vertices_, kVertices * 4 * sizeof(float));
    GSPGPU_FlushDataCache(indices_, kIndices);
    return true;
}

void ReconstructionPass::shutdown() {
    if (dvlb_) { shaderProgramFree(&program_); DVLB_Free(dvlb_); dvlb_ = nullptr; }
    if (vertices_) linearFree(vertices_);
    if (indices_) linearFree(indices_);
    vertices_ = nullptr;
    indices_ = nullptr;
    if (dummy_.data) C3D_TexDelete(&dummy_);
    dummy_ = {};
    linear_ = {};
    nearest_ = {};
    program_ = {};
    loc_geo_ = loc_tcm_ = loc_tap_ = -1;
}

unsigned ReconstructionPass::setup(const C3D_Tex& scene, Viewport vp, int upscaler, float sharpness, Axis axis,
                                   unsigned reserved_stages, bool* sharpen_fell_back) {
    if (!dvlb_) return 0;
    bool sharpen = upscaler == PSSR_UPSCALER_SHARPEN && sharpness > 0;
    if (sharpen && reserved_stages > kTevStages - kSharpenStages) {
        sharpen = false;
        if (sharpen_fell_back) *sharpen_fell_back = true;
    }
    // Views of the caller's texture with this pass's filter; the bound pointers stay valid until the
    // next setup (members), and the texture memory itself belongs to the target.
    linear_ = scene;
    C3D_TexSetFilter(&linear_, GPU_LINEAR, GPU_LINEAR);
    nearest_ = scene;
    C3D_TexSetFilter(&nearest_, GPU_NEAREST, GPU_NEAREST);
    C3D_Tex* source = upscaler == PSSR_UPSCALER_NEAREST ? &nearest_ : &linear_;
    const PresentUniforms u = presentUniforms(vp, sharpen, axis);

    C3D_BindProgram(&program_);
    C3D_AttrInfo* attr = C3D_GetAttrInfo();
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 4);
    C3D_BufInfo* buf = C3D_GetBufInfo();
    BufInfo_Init(buf);
    BufInfo_Add(buf, vertices_, 4 * sizeof(float), 1, 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, loc_geo_, u.geo[0], u.geo[1], u.geo[2], u.geo[3]);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, loc_tcm_, u.tcm[0], u.tcm[1], u.tcm[2], u.tcm[3]);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, loc_tap_, u.tap[0], u.tap[1], u.tap[2], u.tap[3]);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    // citro3d 1.7.1 dereferences units 1/2 even when the TEV does not sample them: the unused ones get
    // the 8x8 dummy, which also keeps them from fetching scene texels for nothing.
    C3D_TexBind(0, source);
    C3D_TexBind(1, sharpen ? source : &dummy_);
    C3D_TexBind(2, sharpen ? source : &dummy_);
    if (sharpen) {
        configureSharpenTev(sharpness);
        return kSharpenStages;
    }
    configureCopyTev();
    return 1;
}

void ReconstructionPass::draw() {
    if (!dvlb_) return;
    C3D_DrawElements(GPU_TRIANGLES, kIndices, C3D_UNSIGNED_BYTE, indices_);
}

}  // namespace pssr
