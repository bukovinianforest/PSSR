#include "target.h"

#include "core.h"
#include "pssr/pssr.h"

namespace pssr {

uint32_t packClearColor(int fmt, uint32_t rgba) {
    const uint32_t r = (rgba >> 24) & 0xFF, g = (rgba >> 16) & 0xFF, b = (rgba >> 8) & 0xFF, a = rgba & 0xFF;
    switch (fmt) {
        case GPU_RB_RGB8: return (r << 16) | (g << 8) | b;
        case GPU_RB_RGB565: return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        case GPU_RB_RGBA5551: return ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a >> 7);
        case GPU_RB_RGBA4: return ((r >> 4) << 12) | ((g >> 4) << 8) | ((b >> 4) << 4) | (a >> 4);
        default: return rgba;  // GPU_RB_RGBA8
    }
}

bool OffscreenTarget::create(int color_format, int depth_format) {
    release();
    const GPU_TEXCOLOR tex_fmt = color_format == PSSR_COLOR_RGB565 ? GPU_RGB565 : GPU_RGBA8;
    const GPU_DEPTHBUF depth = depth_format == PSSR_DEPTH_16 ? GPU_RB_DEPTH16
                             : depth_format == PSSR_DEPTH_24 ? GPU_RB_DEPTH24 : GPU_RB_DEPTH24_STENCIL8;
    color_ = &own_color_;
    if (!C3D_TexInitVRAM(&own_color_, kTargetTexWidth, kTargetTexHeight, tex_fmt)) {
        own_color_ = {};
        return false;
    }
    own_depth_ = vramAlloc(C3D_CalcDepthBufSize(kTargetTexWidth, kTargetTexHeight, depth));
    if (!own_depth_) {
        C3D_TexDelete(&own_color_);
        own_color_ = {};
        return false;
    }
    C3D_TexSetFilter(&own_color_, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&own_color_, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    own_fb_ = C3D_FrameBuf{};
    C3D_FrameBufTex(&own_fb_, &own_color_, GPU_TEXFACE_2D, 0);
    C3D_FrameBufDepth(&own_fb_, own_depth_, depth);
    target_ = &own_fb_;
    owned_ = true;
    return true;
}

bool OffscreenTarget::share(C3D_RenderTarget* target, C3D_Tex* color) {
    release();
    if (!target || !color || !color->data || color->width != kTargetTexWidth || color->height != kTargetTexHeight ||
        !target->frameBuf.depthBuf)
        return false;
    target_ = &target->frameBuf;
    color_ = color;
    owned_ = false;
    return true;
}

void OffscreenTarget::release() {
    // Plain VRAM frees: allowed inside a frame once the GPU no longer reads them.
    if (owned_) {
        if (own_depth_) vramFree(own_depth_);
        if (own_color_.data) C3D_TexDelete(&own_color_);
    }
    own_depth_ = nullptr;
    own_color_ = {};
    own_fb_ = C3D_FrameBuf{};
    color_ = &own_color_;
    target_ = nullptr;
    owned_ = false;
    pending_ = false;
}

void OffscreenTarget::begin(uint32_t clear_rgba, uint32_t clear_depth, unsigned w, unsigned h) {
    if (!target_) return;
    // The clear is a GX memory fill that enters the GPU queue at once, while draws wait in the command
    // buffer until the next split. Split first, so the fill runs after everything drawn so far: in
    // stereo the previous eye's reconstruction still samples this texture.
    C3D_FrameSplit(0);
    C3D_FrameBufClear(target_, C3D_CLEAR_ALL, packClearColor(target_->colorFmt, clear_rgba), clear_depth);
    C3D_SetFrameBuf(target_);
    // The viewport shrinks at the same origin: the scene covers texels [0,w) x [0,h).
    C3D_SetViewport(0, 0, w, h);
    pending_ = true;
}

bool OffscreenTarget::beginResolve(C3D_RenderTarget* display) {
    if (!target_ || !pending_ || !display) return false;
    pending_ = false;
    // Commands stay on the GPU queue; no CPU wait or readback.
    C3D_FrameSplit(0);
    C3D_FrameDrawOn(display);
    return true;
}

}  // namespace pssr
