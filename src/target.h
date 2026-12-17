// Offscreen world target: a 256x512 texture-backed framebuffer (tilted, power-of-two padded) that the
// world is drawn into at a reduced viewport, then sampled by the reconstruction pass. It is a plain
// C3D_FrameBuf, not a C3D_RenderTarget: citro3d refuses to delete render targets inside a frame
// (svcBreak), and PSSR releases its VRAM at a frame start when switched off.
#pragma once

#include <citro3d.h>
#include <cstdint>

namespace pssr {

// Clear value for a colour buffer format: `rgba` is 0xRRGGBBAA, the memory fill writes it raw.
uint32_t packClearColor(int colorbuf_format, uint32_t rgba);

class OffscreenTarget {
public:
    // Allocates the colour texture in VRAM and a depth buffer (PssrColorFormat / PssrDepthFormat values).
    // False on failure; then nothing is held.
    bool create(int color_format, int depth_format);
    // Uses the caller's target instead (never freed here). False unless the texture is 256x512 and the
    // target has a depth buffer.
    bool share(C3D_RenderTarget* target, C3D_Tex* color);
    // Frees what this object owns and forgets a shared target. The GPU must be idle.
    void release();
    bool ready() const { return target_ != nullptr; }
    bool owned() const { return owned_; }

    // Clears the target and binds it with the viewport (0, 0, w, h): the world covers texels
    // [0,w) x [0,h); the caller's projection stays unchanged.
    void begin(uint32_t clear_rgba, uint32_t clear_depth, unsigned w, unsigned h);
    bool pending() const { return pending_; }
    // Ends this frame's offscreen drawing (once per begin) and makes `display` the target. The split
    // flushes the framebuffer before it becomes a sampled texture. False when nothing is pending.
    bool beginResolve(C3D_RenderTarget* display);
    void cancel() { pending_ = false; }

    const C3D_Tex& color() const { return *color_; }

private:
    C3D_Tex own_color_{};
    C3D_Tex* color_ = &own_color_;
    C3D_FrameBuf own_fb_{};
    void* own_depth_ = nullptr;            // VRAM
    C3D_FrameBuf* target_ = nullptr;       // own_fb_ or the shared target's
    bool owned_ = false;
    bool pending_ = false;
};

}  // namespace pssr
