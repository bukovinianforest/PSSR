/*
 * PSSR demo: a rotating scene rendered through PSSR, a native-resolution HUD on the top screen and the
 * options plus live telemetry on the bottom screen.
 *
 *   Up/Down      select an option         Left/Right (or touch a row)  change it
 *   START        exit
 *
 * "GPU load" adds full-screen translucent layers to the world, so the GPU becomes the bottleneck and
 * dynamic resolution has something to react to. Only real hardware shows what a smaller world saves:
 * emulators do not model the PICA200's per-pixel cost.
 */
#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <pssr/pssr.h>

#include "scene_shbin.h"

#define CLEAR_COLOR 0x203048FFu

#define DISPLAY_TRANSFER_FLAGS                                                                       \
    (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |                  \
     GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |    \
     GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

typedef struct { float x, y, z, r, g, b, a; } Vertex;

enum { FLOOR_CELLS = 20 };
enum {
    FLOOR_FIRST = 0,
    FLOOR_COUNT = FLOOR_CELLS * FLOOR_CELLS * 6,
    CUBE_FIRST = FLOOR_COUNT,
    CUBE_COUNT = 36,
    QUAD_FIRST = CUBE_FIRST + CUBE_COUNT,  // unit quad (0,0)-(1,1), white
    QUAD_COUNT = 6,
    VERTEX_COUNT = QUAD_FIRST + QUAD_COUNT,
};

static DVLB_s* dvlb;
static shaderProgram_s program;
static int loc_projection, loc_model_view;
static Vertex* vbo;

// ---- Options shown on the bottom screen ----

enum { OPT_UPSCALER, OPT_RESOLUTION, OPT_SHARPNESS, OPT_LOAD, OPT_COUNT };
static const char* const kUpscalers[] = {"Off", "Nearest", "Bilinear", "Sharpen"};
static const char* const kResolutions[] = {"Native", "Dynamic", "90%", "80%", "70%", "60%", "50%"};
static const float kFixedScales[] = {0, 0, 0.9f, 0.8f, 0.7f, 0.6f, 0.5f};
enum { RESOLUTION_COUNT = 7, MAX_LOAD = 12 };

static int g_selected = OPT_UPSCALER;
static int g_upscaler = PSSR_UPSCALER_BILINEAR;
static int g_resolution = 3;  // 80%
static int g_sharpness = 4;   // x 0.05
static int g_load = 0;        // translucent full-screen layers

static PssrConfig makeConfig(void) {
    PssrConfig c;
    pssr_config_default(&c);
    c.upscaler = (PssrUpscaler)g_upscaler;
    if (g_resolution == 0) c.resolution = PSSR_RESOLUTION_NATIVE;
    else if (g_resolution == 1) c.resolution = PSSR_RESOLUTION_DYNAMIC;
    else {
        c.resolution = PSSR_RESOLUTION_FIXED;
        c.render_scale = kFixedScales[g_resolution];
    }
    c.sharpness = 0.05f * (float)g_sharpness;
    return c;
}

static int wrap(int v, int n) { return (v % n + n) % n; }

static bool changeOption(int option, int delta) {
    switch (option) {
        case OPT_UPSCALER: g_upscaler = wrap(g_upscaler + delta, 4); return true;
        case OPT_RESOLUTION: g_resolution = wrap(g_resolution + delta, RESOLUTION_COUNT); return true;
        case OPT_SHARPNESS: g_sharpness = wrap(g_sharpness + delta, 21); return true;
        case OPT_LOAD: g_load = wrap(g_load + delta, MAX_LOAD + 1); return false;  // not a PSSR setting
    }
    return false;
}

static void printOptions(void) {
    printf("\x1b[1;1HPSSR demo %s\x1b[K", PSSR_VERSION_STRING);
    printf("\x1b[2;1H----------------------------------------");
    for (int i = 0; i < OPT_COUNT; ++i) {
        printf("\x1b[%d;1H%c ", 4 + i, i == g_selected ? '>' : ' ');
        switch (i) {
            case OPT_UPSCALER: printf("Upscaler    < %-8s >", kUpscalers[g_upscaler]); break;
            case OPT_RESOLUTION: printf("Resolution  < %-8s >", kResolutions[g_resolution]); break;
            case OPT_SHARPNESS: printf("Sharpness   < %4.2f     >", 0.05f * (float)g_sharpness); break;
            case OPT_LOAD: printf("GPU load    < %2d layers>", g_load); break;
        }
        printf("\x1b[K");
    }
    printf("\x1b[26;1HUp/Down select, Left/Right change,");
    printf("\x1b[27;1Htouch a row: left half -, right half +");
    printf("\x1b[29;1HSTART: exit\x1b[K");
}

static void printTelemetry(float frame_ms, float cpu_ms, float gpu_ms) {
    const PssrTelemetry* t = pssr_get_telemetry();
    printf("\x1b[10;1HWorld      %ux%u (scale %.2f)\x1b[K", t->width, t->height, (double)t->scale);
    printf("\x1b[11;1HState      %s, VRAM %lu KiB\x1b[K", t->active ? "active" : "native",
           (unsigned long)(t->vram_bytes / 1024));
    printf("\x1b[12;1HFrame %5.1f ms  CPU %5.1f  GPU %5.1f\x1b[K", (double)frame_ms, (double)cpu_ms, (double)gpu_ms);
    printf("\x1b[13;1HBottleneck %s\x1b[K", pssr_bottleneck_name(t->bottleneck));
    printf("\x1b[14;1HChanges    %lu (%s)\x1b[K", (unsigned long)t->scale_changes, pssr_reason_name(t->last_reason));
    printf("\x1b[15;1HRebuilds   %lu, TEV stages %lu\x1b[K", (unsigned long)t->reconstructions,
           (unsigned long)t->tev_stages);
    printf("\x1b[16;1HSubmit     %.3f ms CPU\x1b[K", (double)t->last_submit_cpu_ms);
    printf("\x1b[18;1H%-40.40s", t->error);
}

// ---- Geometry ----

static void setVertex(Vertex* v, float x, float y, float z, float r, float g, float b, float a) {
    v->x = x; v->y = y; v->z = z; v->r = r; v->g = g; v->b = b; v->a = a;
}

static void buildGeometry(void) {
    Vertex* v = vbo + FLOOR_FIRST;
    const float size = 1.0f, origin = -0.5f * FLOOR_CELLS * size;
    for (int j = 0; j < FLOOR_CELLS; ++j)
        for (int i = 0; i < FLOOR_CELLS; ++i) {
            const float x0 = origin + i * size, z0 = origin + j * size, x1 = x0 + size, z1 = z0 + size;
            const float c = ((i + j) & 1) ? 0.85f : 0.15f;
            const float corners[6][2] = {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z0}, {x1, z1}, {x0, z1}};
            for (int k = 0; k < 6; ++k) setVertex(v++, corners[k][0], -1.0f, corners[k][1], c, c * 0.9f, c * 0.8f, 1.0f);
        }
    // Unit cube: each face a different colour, two triangles.
    static const float faces[6][4][3] = {
        {{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},     {{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}},
        {{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}},     {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}},
        {{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}},     {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}},
    };
    static const float colors[6][3] = {{0.95f, 0.30f, 0.25f}, {0.25f, 0.80f, 0.35f}, {0.25f, 0.45f, 0.95f},
                                       {0.95f, 0.85f, 0.25f}, {0.90f, 0.90f, 0.92f}, {0.55f, 0.30f, 0.80f}};
    static const int order[6] = {0, 1, 2, 0, 2, 3};
    v = vbo + CUBE_FIRST;
    for (int f = 0; f < 6; ++f)
        for (int k = 0; k < 6; ++k) {
            const float* p = faces[f][order[k]];
            setVertex(v++, 0.5f * p[0], 0.5f * p[1], 0.5f * p[2], colors[f][0], colors[f][1], colors[f][2], 1.0f);
        }
    static const float quad[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
    v = vbo + QUAD_FIRST;
    for (int k = 0; k < 6; ++k) setVertex(v++, quad[k][0], quad[k][1], 0.0f, 1, 1, 1, 1);
    GSPGPU_FlushDataCache(vbo, VERTEX_COUNT * sizeof(Vertex));
}

// citro3d's constant colour is 0xAABBGGRR.
static u32 abgr(u32 rgba) {
    return ((rgba & 0xFF) << 24) | ((rgba >> 8 & 0xFF) << 16) | ((rgba >> 16 & 0xFF) << 8) | (rgba >> 24);
}

// PSSR's reconstruction changes the shader, attributes, TEV and fixed-function state: set ours again.
static void bindState(const C3D_Mtx* projection, bool depth) {
    C3D_BindProgram(&program);
    C3D_AttrInfo* attr = C3D_GetAttrInfo();
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 4);
    C3D_BufInfo* buf = C3D_GetBufInfo();
    BufInfo_Init(buf);
    BufInfo_Add(buf, vbo, sizeof(Vertex), 2, 0x10);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, loc_projection, projection);
    for (int i = 1; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_CONSTANT, 0);
    C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
    C3D_TexEnvColor(env, 0xFFFFFFFFu);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_DepthTest(depth, GPU_GREATER, depth ? GPU_WRITE_ALL : GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
                   GPU_ONE_MINUS_SRC_ALPHA);
}

static void drawWorld(float iod, float time) {
    C3D_Mtx projection, view, mv;
    if (iod != 0.0f)
        Mtx_PerspStereoTilt(&projection, C3D_AngleFromDegrees(55.0f), C3D_AspectRatioTop, 0.1f, 100.0f, iod, 2.0f, false);
    else
        Mtx_PerspTilt(&projection, C3D_AngleFromDegrees(55.0f), C3D_AspectRatioTop, 0.1f, 100.0f, false);
    bindState(&projection, true);

    Mtx_Identity(&view);
    Mtx_Translate(&view, 0.0f, -0.4f, -6.5f, true);
    Mtx_RotateX(&view, 0.38f, true);
    Mtx_RotateY(&view, 0.15f * time, true);

    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, loc_model_view, &view);
    C3D_DrawArrays(GPU_TRIANGLES, FLOOR_FIRST, FLOOR_COUNT);

    for (int j = -3; j <= 3; ++j)
        for (int i = -3; i <= 3; ++i) {
            const float phase = 0.7f * (float)i + 1.3f * (float)j;
            mv = view;
            Mtx_Translate(&mv, 1.25f * (float)i, -0.3f + 0.25f * sinf(time * 1.5f + phase), 1.25f * (float)j, true);
            Mtx_RotateY(&mv, time + phase, true);
            Mtx_RotateX(&mv, 0.6f * time + phase, true);
            Mtx_Scale(&mv, 0.55f, 0.55f, 0.55f);
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, loc_model_view, &mv);
            C3D_DrawArrays(GPU_TRIANGLES, CUBE_FIRST, CUBE_COUNT);
        }

    // GPU load: translucent full-screen layers (clip space), drawn into the world, so they shrink too.
    if (g_load > 0) {
        C3D_Mtx identity;
        Mtx_Identity(&identity);
        bindState(&identity, false);
        for (int k = 0; k < g_load; ++k) {
            Mtx_Identity(&mv);
            Mtx_Translate(&mv, -1.0f, -1.0f, -0.5f, true);
            Mtx_Scale(&mv, 2.0f, 2.0f, 1.0f);
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, loc_model_view, &mv);
            C3D_TexEnvColor(C3D_GetTexEnv(0), abgr((k & 1) ? 0xFF60400Cu : 0x3080FF0Cu));
            C3D_DrawArrays(GPU_TRIANGLES, QUAD_FIRST, QUAD_COUNT);
        }
    }
}

static void rect(float x, float y, float w, float h, u32 rgba) {
    C3D_Mtx mv;
    Mtx_Identity(&mv);
    Mtx_Translate(&mv, x, y, 0.0f, true);
    Mtx_Scale(&mv, w, h, 1.0f);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, loc_model_view, &mv);
    C3D_TexEnvColor(C3D_GetTexEnv(0), abgr(rgba));
    C3D_DrawArrays(GPU_TRIANGLES, QUAD_FIRST, QUAD_COUNT);
}

// Native-resolution HUD in screen pixels: one-pixel lines that would blur if they were scaled.
static void drawHud(void) {
    C3D_Mtx projection;
    Mtx_OrthoTilt(&projection, 0.0f, 400.0f, 240.0f, 0.0f, 1.0f, -1.0f, true);
    bindState(&projection, false);
    const PssrTelemetry* t = pssr_get_telemetry();
    // Frame and crosshair.
    rect(2, 2, 396, 1, 0xFFFFFFC0u);
    rect(2, 237, 396, 1, 0xFFFFFFC0u);
    rect(2, 2, 1, 236, 0xFFFFFFC0u);
    rect(397, 2, 1, 236, 0xFFFFFFC0u);
    rect(192, 120, 17, 1, 0xFFFFFFFFu);
    rect(200, 112, 1, 17, 0xFFFFFFFFu);
    // Ruler: lines every two pixels.
    for (int i = 0; i < 24; ++i) rect(8.0f + 2.0f * (float)i, 8, 1, (i % 4) ? 6.0f : 10.0f, 0xFFFFFFFFu);
    // World size bar: the share of the native width that is rendered now.
    rect(8, 222, 100, 8, 0x00000080u);
    rect(8, 222, 100.0f * (float)t->width / (float)PSSR_SCREEN_WIDTH, 8,
         t->active ? 0x40E070FFu : 0xA0A0A0FFu);
}

static float msFromTicks(u64 ticks) { return (float)ticks / (float)CPU_TICKS_PER_MSEC; }

int main(void) {
    gfxInitDefault();
    gfxSet3D(true);  // the slider decides; at 0 the right eye is skipped
    consoleInit(GFX_BOTTOM, NULL);
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);

    C3D_RenderTarget* left = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    C3D_RenderTarget* right = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    C3D_RenderTargetSetOutput(left, GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
    C3D_RenderTargetSetOutput(right, GFX_TOP, GFX_RIGHT, DISPLAY_TRANSFER_FLAGS);

    dvlb = DVLB_ParseFile((u32*)scene_shbin, scene_shbin_size);
    shaderProgramInit(&program);
    shaderProgramSetVsh(&program, &dvlb->DVLE[0]);
    loc_projection = shaderInstanceGetUniformLocation(program.vertexShader, "projection");
    loc_model_view = shaderInstanceGetUniformLocation(program.vertexShader, "modelView");
    vbo = (Vertex*)linearAlloc(VERTEX_COUNT * sizeof(Vertex));
    buildGeometry();

    // PSSR: default target (RGBA8 + D24S8, 1 MiB VRAM), compact fallback when VRAM is short.
    PssrInitInfo info;
    pssr_init_info_default(&info);
    info.compact_fallback = true;
    PssrConfig config = makeConfig();
    pssr_init(&info, &config);

    printOptions();
    u64 last_start = svcGetSystemTick();
    float last_wait = 0.0f, time = 0.0f;
    unsigned frame = 0;

    while (aptMainLoop()) {
        // Timing of the frame that just ended, for dynamic resolution.
        const u64 start = svcGetSystemTick();
        PssrFrameTiming timing;
        timing.frame_ms = msFromTicks(start - last_start);
        timing.cpu_ms = timing.frame_ms - last_wait;
        timing.gpu_ms = C3D_GetDrawingTime();
        timing.representative = frame > 60;  // skip the first two seconds
        if (frame > 0) pssr_observe(&timing);
        last_start = start;

        hidScanInput();
        const u32 down = hidKeysDown();
        if (down & KEY_START) break;
        bool changed = false, redraw = false;
        if (down & KEY_DUP) { g_selected = wrap(g_selected - 1, OPT_COUNT); redraw = true; }
        if (down & KEY_DDOWN) { g_selected = wrap(g_selected + 1, OPT_COUNT); redraw = true; }
        if (down & (KEY_DLEFT | KEY_DRIGHT)) {
            changed = changeOption(g_selected, (down & KEY_DLEFT) ? -1 : 1);
            redraw = true;
        }
        if (down & KEY_TOUCH) {
            touchPosition touch;
            hidTouchRead(&touch);
            const int row = touch.py / 8 + 1 - 4;  // console rows are 8 pixels, options start at row 4
            if (row >= 0 && row < OPT_COUNT) {
                g_selected = row;
                changed = changeOption(row, touch.px < 160 ? -1 : 1);
                redraw = true;
            }
        }
        if (changed) {
            config = makeConfig();
            pssr_set_config(&config);  // applied by the next pssr_frame_begin
        }
        if (redraw) printOptions();

        const float slider = osGet3DSliderState();
        const float iod = slider / 3.0f;
        time += 1.0f / 30.0f;

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        last_wait = msFromTicks(svcGetSystemTick() - start);
        pssr_frame_begin(0);

        pssr_world_begin(left, CLEAR_COLOR, 0);
        drawWorld(-iod, time);
        pssr_world_end(left);
        drawHud();
        if (iod > 0.0f) {
            pssr_world_begin(right, CLEAR_COLOR, 0);
            drawWorld(iod, time);
            pssr_world_end(right);
            drawHud();
        }
        C3D_FrameEnd(0);

        if (frame % 15 == 0) printTelemetry(timing.frame_ms, timing.cpu_ms, timing.gpu_ms);
        ++frame;
    }

    // Wait for the GPU before freeing what it may still read.
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C3D_FrameEnd(0);
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C3D_FrameEnd(0);
    pssr_exit();
    linearFree(vbo);
    shaderProgramFree(&program);
    DVLB_Free(dvlb);
    C3D_RenderTargetDelete(right);
    C3D_RenderTargetDelete(left);
    C3D_Fini();
    gfxExit();
    return 0;
}
