// CPU API-contract mock of the citro3d/libctru subset PSSR uses. Not a PICA renderer or emulator:
// it records allocations, bindings, uniforms, targets and the TEV state so host tests can check
// lifetimes, frame order and citro3d's non-null texture-unit contract.
#pragma once
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s32 = int32_t;

enum GPU_TEXCOLOR { GPU_RGBA8 = 0, GPU_RGB565 = 3, GPU_L8 = 7 };
enum GPU_COLORBUF { GPU_RB_RGBA8 = 0, GPU_RB_RGB8 = 1, GPU_RB_RGBA5551 = 2, GPU_RB_RGB565 = 3, GPU_RB_RGBA4 = 4 };
enum GPU_DEPTHBUF { GPU_RB_DEPTH16 = 0, GPU_RB_DEPTH24 = 2, GPU_RB_DEPTH24_STENCIL8 = 3 };
enum {
    GPU_NEAREST = 100, GPU_LINEAR, GPU_CLAMP_TO_EDGE, GPU_TEXFACE_2D, GPU_REPEAT, C3D_CLEAR_ALL, GPU_FLOAT,
    GPU_SCISSOR_DISABLE, GPU_ALWAYS, GPU_WRITE_COLOR, GPU_CULL_NONE, GPU_NO_FOG, GPU_PLAIN_DENSITY, GPU_BLEND_ADD,
    GPU_ONE, GPU_ZERO, C3D_RGB, C3D_Alpha, GPU_TEXTURE0, GPU_TEXTURE1, GPU_TEXTURE2, GPU_ADD_SIGNED, GPU_CONSTANT,
    GPU_REPLACE, GPU_PREVIOUS, GPU_MULTIPLY_ADD, GPU_INTERPOLATE, GPU_MODULATE, GPU_SUBTRACT,
    GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR, GPU_TEVOP_RGB_SRC_R, GPU_TEVOP_RGB_SRC_G,
    GPU_TEVOP_RGB_SRC_B, GPU_TRIANGLES, C3D_UNSIGNED_BYTE, GPU_VERTEX_SHADER
};
#define SYSCLOCK_ARM11 268111856ull

struct C3D_Tex { void* data = nullptr; int filter = 0; u16 width = 0, height = 0; int fmt = 0; };
struct C3D_FrameBuf {
    void* colorBuf = nullptr;
    void* depthBuf = nullptr;
    u16 width = 0, height = 0;
    GPU_COLORBUF colorFmt = GPU_RB_RGBA8;
    GPU_DEPTHBUF depthFmt = GPU_RB_DEPTH24_STENCIL8;
};
// The library never creates or deletes render targets (citro3d forbids deleting them inside a frame):
// the mock has no C3D_RenderTargetCreate*/C3D_RenderTargetDelete, so such a call would not compile.
struct C3D_RenderTarget { C3D_FrameBuf frameBuf; };
struct DVLE_s {};
struct DVLB_s { DVLE_s DVLE[1]; };
struct shaderProgram_s { void* vertexShader = nullptr; };
struct C3D_AttrInfo {};
struct C3D_BufInfo {};
struct C3D_TexEnv { int src[3]{}, op[3]{}, func = 0; uint32_t color = 0; };

namespace mock_gpu {
struct Clear { C3D_FrameBuf* fb; u32 color, depth; unsigned order; };
inline unsigned allocs = 0, live = 0, fail = 0, splits = 0, element_draws = 0, element_count = 0;
inline unsigned viewport_w = 0, viewport_h = 0, events = 0;
inline unsigned last_split_event = 0, last_clear_event = 0;
inline u32 vram_free = 64u << 20, vram_used = 0;
inline u64 tick = 0;
inline float uniform[8][4]{};
inline bool fail_uniform = false;
inline C3D_RenderTarget* target = nullptr;  // last C3D_FrameDrawOn (nullptr after C3D_SetFrameBuf)
inline C3D_FrameBuf* framebuf = nullptr;    // the framebuffer draws go to
inline std::vector<std::pair<int, C3D_Tex*>> binds;  // every bind since the test last cleared it
inline C3D_Tex* unit[3]{};                          // currently bound per texture unit
inline std::vector<Clear> clears;
inline void* alloc(size_t n) {
    if (++allocs == fail) return nullptr;
    void* p = std::calloc(1, n);
    assert(p);
    ++live;
    return p;
}
inline void free(void* p) { if (p) { assert(live); --live; std::free(p); } }
inline void reset(unsigned fail_at = 0) {
    assert(!live);
    allocs = splits = element_draws = element_count = viewport_w = viewport_h = events = 0;
    last_split_event = last_clear_event = 0;
    fail = fail_at;
    fail_uniform = false;
    vram_free = 64u << 20;
    vram_used = 0;
    target = nullptr;
    framebuf = nullptr;
    binds.clear();
    clears.clear();
    unit[0] = unit[1] = unit[2] = nullptr;
}
}  // namespace mock_gpu

inline u32 vramSpaceFree() { return mock_gpu::vram_free; }
inline u64 svcGetSystemTick() { return mock_gpu::tick += 268111; }  // 1 ms per call
inline bool C3D_TexInitVRAM(C3D_Tex* t, int w, int h, int fmt) {
    const u32 bytes = u32(w) * u32(h) * (fmt == GPU_RGB565 ? 2u : 4u);
    if (bytes > mock_gpu::vram_free) return false;
    t->data = mock_gpu::alloc(bytes);
    if (!t->data) return false;
    mock_gpu::vram_free -= bytes;
    mock_gpu::vram_used += bytes;
    t->width = u16(w); t->height = u16(h); t->fmt = fmt;
    return true;
}
inline bool C3D_TexInit(C3D_Tex* t, int w, int h, int fmt) {
    t->data = mock_gpu::alloc(size_t(w) * h);
    t->width = u16(w); t->height = u16(h); t->fmt = fmt;
    return t->data != nullptr;
}
inline void C3D_TexDelete(C3D_Tex* t) {
    if (t->fmt != GPU_L8 && t->data) {
        const u32 bytes = u32(t->width) * t->height * (t->fmt == GPU_RGB565 ? 2u : 4u);
        mock_gpu::vram_free += bytes;
        mock_gpu::vram_used -= bytes;
    }
    mock_gpu::free(t->data);
    t->data = nullptr;
}
inline u32 C3D_CalcDepthBufSize(u32 w, u32 h, GPU_DEPTHBUF d) { return w * h * (d == GPU_RB_DEPTH16 ? 2u : d == GPU_RB_DEPTH24 ? 3u : 4u); }
inline void* vramAlloc(size_t n) {
    if (n > mock_gpu::vram_free) return nullptr;
    void* p = mock_gpu::alloc(n + sizeof(size_t));
    if (!p) return nullptr;
    *static_cast<size_t*>(p) = n;
    mock_gpu::vram_free -= u32(n);
    mock_gpu::vram_used += u32(n);
    return static_cast<size_t*>(p) + 1;
}
inline void vramFree(void* p) {
    if (!p) return;
    size_t* base = static_cast<size_t*>(p) - 1;
    mock_gpu::vram_free += u32(*base);
    mock_gpu::vram_used -= u32(*base);
    mock_gpu::free(base);
}
inline void C3D_FrameBufTex(C3D_FrameBuf* fb, C3D_Tex* t, int, int) {
    assert(t && t->data);
    fb->colorBuf = t->data;
    fb->width = t->width;
    fb->height = t->height;
    fb->colorFmt = t->fmt == GPU_RGB565 ? GPU_RB_RGB565 : GPU_RB_RGBA8;
}
inline void C3D_FrameBufDepth(C3D_FrameBuf* fb, void* buf, GPU_DEPTHBUF fmt) { fb->depthBuf = buf; fb->depthFmt = fmt; }
inline void C3D_FrameBufClear(C3D_FrameBuf* fb, int, u32 color, u32 depth) {
    assert(fb);
    mock_gpu::last_clear_event = ++mock_gpu::events;
    mock_gpu::clears.push_back({fb, color, depth, mock_gpu::events});
}
inline void C3D_RenderTargetClear(C3D_RenderTarget* t, int bits, u32 color, u32 depth) {
    assert(t);
    C3D_FrameBufClear(&t->frameBuf, bits, color, depth);
}
inline void C3D_SetFrameBuf(C3D_FrameBuf* fb) { assert(fb); mock_gpu::framebuf = fb; mock_gpu::target = nullptr; }
inline DVLB_s* DVLB_ParseFile(u32*, unsigned) { return static_cast<DVLB_s*>(mock_gpu::alloc(sizeof(DVLB_s))); }
inline void DVLB_Free(DVLB_s* p) { mock_gpu::free(p); }
inline void* linearAlloc(size_t n) { return mock_gpu::alloc(n); }
inline void linearFree(void* p) { mock_gpu::free(p); }
inline void shaderProgramInit(shaderProgram_s*) {}
inline void shaderProgramSetVsh(shaderProgram_s*, DVLE_s*) {}
inline void shaderProgramFree(shaderProgram_s*) {}
inline void C3D_TexBind(int unit, C3D_Tex* texture) {
    assert(texture && texture->data);  // NULL on unit 1/2 crashes in real citro3d 1.7.1
    assert(mock_gpu::splits);
    mock_gpu::binds.emplace_back(unit, texture);
    if (unit >= 0 && unit < 3) mock_gpu::unit[unit] = texture;
}
inline void C3D_FrameSplit(int) { ++mock_gpu::splits; mock_gpu::last_split_event = ++mock_gpu::events; }
inline void C3D_FrameDrawOn(C3D_RenderTarget* t) { assert(t); mock_gpu::target = t; mock_gpu::framebuf = &t->frameBuf; }
inline void C3D_SetViewport(unsigned, unsigned, unsigned w, unsigned h) { mock_gpu::viewport_w = w; mock_gpu::viewport_h = h; }
inline void C3D_DrawElements(int, unsigned count, int, const void* indices) {
    for (C3D_Tex* t : mock_gpu::unit) assert(t && t->data);  // units 0-2 must hold valid textures
    assert(indices);
    ++mock_gpu::element_draws;
    mock_gpu::element_count = count;
}
inline int shaderInstanceGetUniformLocation(void*, const char* name) {
    if (mock_gpu::fail_uniform) return -1;
    return name[0] == 'g' ? 0 : name[1] == 'c' ? 1 : 2;  // geo, tcm, tap
}
inline void C3D_FVUnifSet(int, int loc, float x, float y, float z, float w) {
    assert(loc >= 0 && loc < 8);
    mock_gpu::uniform[loc][0] = x; mock_gpu::uniform[loc][1] = y; mock_gpu::uniform[loc][2] = z; mock_gpu::uniform[loc][3] = w;
}
inline C3D_AttrInfo* C3D_GetAttrInfo() { static C3D_AttrInfo a; return &a; }
inline C3D_BufInfo* C3D_GetBufInfo() { static C3D_BufInfo b; return &b; }
inline C3D_TexEnv* C3D_GetTexEnv(int i) { static C3D_TexEnv e[6]; assert(i >= 0 && i < 6); return &e[i]; }
inline void C3D_TexSetFilter(C3D_Tex* t, int mag, int) { t->filter = mag; }
template <class... T> void C3D_TexSetWrap(T...) {}
template <class... T> void C3D_TexFlush(T...) {}
template <class... T> void GSPGPU_FlushDataCache(T...) {}
template <class... T> void C3D_BindProgram(T...) {}
template <class... T> void AttrInfo_Init(T...) {}
template <class... T> void AttrInfo_AddLoader(T...) {}
template <class... T> void BufInfo_Init(T...) {}
template <class... T> void BufInfo_Add(T...) {}
template <class... T> void C3D_SetScissor(T...) {}
template <class... T> void C3D_DepthTest(T...) {}
template <class... T> void C3D_AlphaTest(T...) {}
template <class... T> void C3D_CullFace(T...) {}
template <class... T> void C3D_FogGasMode(T...) {}
template <class... T> void C3D_AlphaBlend(T...) {}
inline void C3D_TexEnvInit(C3D_TexEnv* e) {
    *e = {};
    e->src[0] = GPU_PREVIOUS;
    e->func = GPU_REPLACE;
    e->color = 0xFFFFFFFFu;
    for (auto& o : e->op) o = GPU_TEVOP_RGB_SRC_COLOR;
}
inline void C3D_TexEnvSrc(C3D_TexEnv* e, int mode, int a, int b = 0, int c = 0) {
    if (mode == C3D_RGB) { e->src[0] = a; e->src[1] = b; e->src[2] = c; }
}
inline void C3D_TexEnvFunc(C3D_TexEnv* e, int mode, int f) { if (mode == C3D_RGB) e->func = f; }
inline void C3D_TexEnvColor(C3D_TexEnv* e, uint32_t c) { e->color = c; }
inline void C3D_TexEnvOpRgb(C3D_TexEnv* e, int a, int b = GPU_TEVOP_RGB_SRC_COLOR, int c = GPU_TEVOP_RGB_SRC_COLOR) {
    e->op[0] = a; e->op[1] = b; e->op[2] = c;
}
