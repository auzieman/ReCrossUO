// SPDX-License-Identifier: AGPL-3.0-or-later
//
// AmigaOS 4 render backend: graphics.library CompositeTags() through amicomp,
// no OpenGL. Implements the same immediate-mode entry points as
// RenderDraw_GL1.cpp (USE_GL1 keeps the command flow: RenderAdd_* calls land
// here directly) and reproduces that backend's fixed-function look:
//
//  - every texture is a displayable ARGB bitmap; quads, rotated quads, land
//    tiles, shadows and the sitting-character strip become textured triangles
//  - glColor modulation and the GL1 hue approximation become a per-draw tint
//    (COMPFLAG_Color1Modulate)
//  - glOrtho/glViewport/glTranslatef become a 2D scene -> target mapping;
//    scissor and viewport become the destination clip rectangle
//  - framebuffer objects are offscreen bitmaps that double as textures
//  - depth is not emulated: the client already submits the world in the
//    isometric painter's order (land first, then statics/mobiles)
//  - stencil is not emulated; stencil mask passes write no colour
//    (ColorMask_None) and are skipped, so masked draws come out unmasked
//  - multiply-style blends (the light pass) have no Porter/Duff operator and
//    are skipped: the world draws at full brightness

#if defined(USE_GL1) && defined(XUO_RENDER_COMPOSITING)
#include "Globals.h"
#include "../Renderer/RenderAPI.h"
#define RENDERER_INTERNAL
#include "../Renderer/RenderInternal.h"
#include "AmigaOS/amicomp.h"
#include <xuocore/uodata_color.h> // uo_hue_get_color16
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <deque>
#include <vector>
#include <algorithm>
#include <string>

extern uint64_t g_FrameProfileUs[20];
uint32_t Render_TextureMemoryKiB();

#define XUO_M_PI 3.14159265358979323846264338327950288

namespace
{

struct CompTexture
{
    amicomp_bitmap *bitmap = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool ownsBitmap = false; // false for a framebuffer's colour texture
    bool used = false;
    std::vector<uint32_t> cpu;   // ARGB copy for the CPU world raster
    std::vector<uint16_t> cpu16; // or the A1R5G5B5 original (UO art), half the size
    uint32_t gen = 0;            // creation serial: a reused handle is a new texture
    bool lazy = false;           // VRAM bitmap made on the first GPU draw (Comp_TexBitmap)
};

struct CompFrameBuffer
{
    amicomp_bitmap *bitmap = nullptr;
    texture_handle_t texture = RENDER_TEXTUREHANDLE_INVALID;
    bool used = false;
};

// scene (draw command) coordinates -> target pixels
struct CompView
{
    float left = 0.f;
    float top = 0.f;
    float scaleX = 1.f;
    float scaleY = 1.f;
    int vpX = 0;
    int vpY = 0; // top row of the viewport in the target
    int vpW = 0;
    int vpH = 0;
};

struct
{
    SDL_Window *window = nullptr;
    bool ready = false;

    std::vector<CompTexture> textures;     // handle = index + 1
    uint32_t textureGen = 0;
    uint64_t cpuTextureBytes = 0;          // CPU copies, counted in the texture budget
    uint32_t texCreated = 0, texMaterialised = 0; // per stats window
    std::vector<CompFrameBuffer> buffers;  // handle = index + 1

    amicomp_bitmap *backbuffer = nullptr;
    uint32_t backW = 0;
    uint32_t backH = 0;

    amicomp_bitmap *target = nullptr; // backbuffer or a framebuffer bitmap
    bool targetIsWindow = true;

    CompView view;
    float tx = 0.f; // accumulated SetModelViewTranslation
    float ty = 0.f;

    bool scissor = false;
    amicomp_rect scissorRect = { 0, 0, 0, 0 };

    bool blend = false;
    BlendFactor blendSrc = BlendFactor_SrcAlpha;
    BlendFactor blendDst = BlendFactor_OneMinusSrcAlpha;
    BlendEquation blendEq = BlendEquation_Add;
    bool alphaTest = true;
    ColorMask colorMask = ColorMask_All;

    float clearColor[4] = { 0.f, 0.f, 0.f, 1.f };
    float palette[96] = {};
    int drawMode = SDM_NO_COLOR;

    amicomp_bitmap *white = nullptr;     // 1x1, lines
    amicomp_bitmap *discSolid = nullptr; // circles
    amicomp_bitmap *discGradient = nullptr;

    uint32_t frames = 0;
    bool loggedFailure = false;
    bool loggedMultiply = false;

    // why draws were dropped (reset with each stats line)
    struct
    {
        uint32_t quads, blits, strips;
        uint32_t noTexture, opSkip, multiply, noVertex, emptySrc, offscreen;
    } diag = {};

    // CPU world raster (Render_CompWorldBegin/End): the world pass blends
    // into a RAM buffer and goes to the GPU in one upload, instead of one
    // CompositeTags call (~0.3 ms) per sprite
    struct
    {
        bool active = false;
        amicomp_rect rect = { 0, 0, 0, 0 }; // target pixels covered
        std::vector<uint32_t> buf;           // rect.w * rect.h ARGB (32-bit mode)
        std::vector<uint16_t> buf16;         // or 0RGB1555 (15-bit mode, the default)
        bool use15 = true;                   // cleared when the driver refuses the 15-bit path
        amicomp_bitmap *bitmap = nullptr;    // VRAM upload target
        uint32_t cpuDraws = 0, skipped = 0, pixels = 0;
        bool needClear = false; // Begin defers the clear until the land is known
        // land layer saved after the land pass (Render_CompWorldSaveLand)
        std::vector<uint16_t> land16;
        std::vector<uint32_t> land32;
        amicomp_rect landRect = { 0, 0, 0, 0 };
        bool landSaved = false;
        bool landUse15 = true;
        uint32_t landHits = 0, landMisses = 0, landScrolls = 0;
        // Render_CompWorldScrollLand: while the land pass redraws only the
        // newly exposed edges, sprites are clipped to these strips
        amicomp_rect landStrip[2] = {};
        int landStrips = 0;
        // damage tracking: after the land layer is in place, sprites are
        // recorded instead of blended; Render_CompWorldEnd compares the list
        // with the previous frame's and redraws and uploads only what changed
        struct Draw
        {
            amicomp_rect r;    // touched pixels (clipped)
            amicomp_rect clip;
            int dx, dy;
            uint32_t handle, gen, alpha;
            uint16_t hue;
            uint8_t op, flags; // flags: 1 mirror, 2 partial hue
            uint32_t hash;
        };
        std::vector<Draw> draws, prevDraws;
        bool record = false;       // sprites go to draws
        bool restorePending = false; // the buffer holds last frame; restore land per damaged rect
        bool fullDamage = true;
        // the view scrolled (Render_CompWorldScrollLand): the buffer, the land
        // layer and (at the end) the VRAM copy are shifted by (scrollX, scrollY)
        // and last frame's sprites compared at their shifted places
        bool scrolling = false;
        bool landSwapped = false; // the land pass draws into the land layer
        int scrollX = 0, scrollY = 0;
        bool prevValid = false;    // prevDraws matches what the VRAM bitmap holds
        amicomp_rect prevRect = { 0, 0, 0, 0 };
        uint32_t framesSkipped = 0, framesPartial = 0, framesFull = 0;
        uint64_t uploadPixels = 0;
    } world;

    // UO hue for the next colourising draw (Render_CompSetHue), as a 32-entry
    // RGB555 table indexed by the pixel's red channel
    uint16_t hue = 0;

    // integer fast path (Comp_DrawQuadFast): the view maps scene to target
    // 1:1 by an integer offset, and the accumulated translation is integral
    bool fastView = false;
    int fastOffX = 0;
    int fastOffY = 0;
    bool fastTx = true;
    int txI = 0;
    int tyI = 0;
    uint32_t fastQuads = 0, slowQuads = 0;

    // one-frame command trace, armed by changing ENV:XUO_COMP_TRACE
    bool trace = false;
    uint32_t traceLines = 0;
} g_comp;

#define COMP_TRACE(...)                                                                \
    do                                                                                 \
    {                                                                                  \
        if (g_comp.trace && g_comp.traceLines < 4000)                                  \
        {                                                                              \
            g_comp.traceLines++;                                                       \
            Info(Renderer, "trace: " __VA_ARGS__);                                     \
        }                                                                              \
    } while (0)

const char *Comp_TargetName()
{
    if (g_comp.target == nullptr)
    {
        return "none";
    }
    if (g_comp.target == g_comp.backbuffer)
    {
        return "back";
    }
    static char name[16];
    for (size_t i = 0; i < g_comp.buffers.size(); i++)
    {
        if (g_comp.buffers[i].used && g_comp.buffers[i].bitmap == g_comp.target)
        {
            snprintf(name, sizeof(name), "fb%u", unsigned(i + 1));
            return name;
        }
    }
    return "other";
}

std::deque<SetScissorCmd> s_ScissorList;

CompTexture *Comp_Texture(texture_handle_t handle)
{
    if (handle == RENDER_TEXTUREHANDLE_INVALID || handle == 0 || handle > g_comp.textures.size())
    {
        return nullptr;
    }
    CompTexture &t = g_comp.textures[handle - 1];
    return (t.used && (t.bitmap || t.lazy)) ? &t : nullptr;
}

// The texture's VRAM bitmap, made from the CPU copy on first use: sprites
// that only ever reach the CPU world raster never take VRAM or an upload.
amicomp_bitmap *Comp_TexBitmap(CompTexture *t)
{
    if (t == nullptr || t->bitmap != nullptr || !t->lazy)
    {
        return t != nullptr ? t->bitmap : nullptr;
    }
    amicomp_bitmap *bm = amicomp_bitmap_create(t->width, t->height);
    if (!bm)
    {
        return nullptr;
    }
    g_comp.texMaterialised++;
    if (!t->cpu16.empty())
    {
        const size_t count = t->cpu16.size();
        std::vector<uint32_t> argb(count);
        const uint16_t *src = t->cpu16.data();
        for (size_t i = 0; i < count; i++)
        {
            const uint32_t c = src[i];
            const uint32_t r = (c >> 10) & 0x1F, g = (c >> 5) & 0x1F, b = c & 0x1F;
            argb[i] = ((c & 0x8000) ? 0xFF000000u : 0u) | (((r << 3) | (r >> 2)) << 16) |
                      (((g << 3) | (g >> 2)) << 8) | ((b << 3) | (b >> 2));
        }
        amicomp_bitmap_upload(bm, argb.data(), t->width);
    }
    else
    {
        amicomp_bitmap_upload(bm, t->cpu.data(), t->width);
    }
    t->bitmap = bm;
    t->ownsBitmap = true;
    return bm;
}

texture_handle_t Comp_AddTexture(amicomp_bitmap *bitmap, uint32_t w, uint32_t h, bool owns)
{
    CompTexture entry;
    entry.bitmap = bitmap;
    entry.width = w;
    entry.height = h;
    entry.ownsBitmap = owns;
    entry.used = true;
    entry.gen = ++g_comp.textureGen;
    for (size_t i = 0; i < g_comp.textures.size(); i++)
    {
        if (!g_comp.textures[i].used)
        {
            g_comp.textures[i] = entry;
            return texture_handle_t(i + 1);
        }
    }
    g_comp.textures.push_back(entry);
    return texture_handle_t(g_comp.textures.size());
}

uint8_t Comp_Byte(float v)
{
    if (v <= 0.f)
    {
        return 0;
    }
    if (v >= 1.f)
    {
        return 255;
    }
    return uint8_t(v * 255.f + 0.5f);
}

uint32_t Comp_PackARGB(float r, float g, float b, float a)
{
    return (uint32_t(Comp_Byte(a)) << 24) | (uint32_t(Comp_Byte(r)) << 16) |
           (uint32_t(Comp_Byte(g)) << 8) | uint32_t(Comp_Byte(b));
}

// RenderDrawGL1_ApplyColor: the state/command colour, with the GL1 hue
// approximation (top palette entries) for the colourising draw modes
void Comp_Color(const float4 &cmdColor, const RenderState *state, int drawMode, float out[4])
{
    const float4 &resolved =
        state ? RenderState_ResolveColor(cmdColor, state) : cmdColor;
    float r = 1.f, g = 1.f, b = 1.f, a = 1.f;
    if (resolved != g_ColorInvalid)
    {
        r = resolved[0];
        g = resolved[1];
        b = resolved[2];
        a = resolved[3];
    }
    int mode = drawMode;
    if (mode >= SDM_CHECKTRANS_BASE)
    {
        mode -= SDM_CHECKTRANS_BASE;
    }
    switch (mode)
    {
        case SDM_COLORED:
        case SDM_PARTIAL_HUE:
        case SDM_LAND_COLORED:
            r *= g_comp.palette[93];
            g *= g_comp.palette[94];
            b *= g_comp.palette[95];
            break;
        case SDM_TEXT_COLORED:
        case SDM_TEXT_COLORED_NO_BLACK:
            r *= g_comp.palette[90];
            g *= g_comp.palette[91];
            b *= g_comp.palette[92];
            break;
        case SDM_SPECTRAL:
            r *= 1.5f;
            g *= 1.5f;
            b *= 1.5f;
            break;
        case SDM_SPECIAL_SPECTRAL:
            r *= 0.5f;
            g *= 0.5f;
            b *= 0.5f;
            break;
        default:
            break;
    }
    out[0] = r;
    out[1] = g;
    out[2] = b;
    out[3] = a;
}

// Maps the GL blend state onto a Porter/Duff operator. Returns false when the
// draw must be skipped (no colour writes, or a blend with no equivalent).
bool Comp_Operator(enum amicomp_op *op, float *alpha)
{
    if (g_comp.colorMask == ColorMask_None)
    {
        g_comp.diag.opSkip++;
        return false;
    }
    if (!g_comp.blend)
    {
        // GL writes the fragment opaque; the alpha test (GREATER 0) drops the
        // transparent texels, which Src_Over_Dest does for 1-bit alpha too
        *alpha = (*alpha > 0.f) ? 1.f : 0.f;
        *op = g_comp.alphaTest ? AMICOMP_OVER : AMICOMP_COPY;
        if (*alpha <= 0.f)
        {
            g_comp.diag.opSkip++;
        }
        return *alpha > 0.f;
    }
    if (g_comp.blendEq != BlendEquation_Add)
    {
        g_comp.diag.opSkip++;
        return false;
    }
    const BlendFactor s = g_comp.blendSrc;
    const BlendFactor d = g_comp.blendDst;
    if ((s == BlendFactor_One && d == BlendFactor_One) ||
        (s == BlendFactor_SrcAlpha && d == BlendFactor_One) ||
        (s == BlendFactor_SrcColor && d == BlendFactor_OneMinusSrcColor) ||
        (s == BlendFactor_OneMinusSrcAlpha && d == BlendFactor_One))
    {
        *op = AMICOMP_ADD;
        return true;
    }
    if (s == BlendFactor_Zero || s == BlendFactor_DstColor || d == BlendFactor_SrcColor)
    {
        if (!g_comp.loggedMultiply)
        {
            g_comp.loggedMultiply = true;
            Warning(Renderer, "compositing: multiply blend (%d,%d) is not supported, skipped",
                    int(s), int(d));
        }
        g_comp.diag.multiply++;
        return false;
    }
    *op = AMICOMP_OVER;
    return true;
}

void Comp_Map(float sx, float sy, float *ox, float *oy)
{
    const CompView &v = g_comp.view;
    *ox = float(v.vpX) + (sx + g_comp.tx - v.left) * v.scaleX;
    *oy = float(v.vpY) + (sy + g_comp.ty - v.top) * v.scaleY;
}

// viewport intersected with the scissor box
amicomp_rect Comp_Clip()
{
    const CompView &v = g_comp.view;
    int x0 = v.vpX, y0 = v.vpY, x1 = v.vpX + v.vpW, y1 = v.vpY + v.vpH;
    if (g_comp.scissor)
    {
        const amicomp_rect &s = g_comp.scissorRect;
        x0 = (s.x > x0) ? s.x : x0;
        y0 = (s.y > y0) ? s.y : y0;
        x1 = (s.x + s.w < x1) ? s.x + s.w : x1;
        y1 = (s.y + s.h < y1) ? s.y + s.h : y1;
    }
    if (x1 < x0)
    {
        x1 = x0;
    }
    if (y1 < y0)
    {
        y1 = y0;
    }
    return amicomp_rect{ x0, y0, x1 - x0, y1 - y0 };
}

void Comp_CheckResult(int ok)
{
    if (!ok && !g_comp.loggedFailure)
    {
        g_comp.loggedFailure = true;
        uint32_t calls = 0, failures = 0, last = 0;
        amicomp_take_stats(&calls, &failures, &last);
        Warning(Renderer, "compositing: CompositeTags failed (error %u)", last);
    }
}

// A triangle strip of scene-space points with source-pixel coordinates.
struct StripVertex
{
    float x, y, s, t;
};

void Comp_DrawStrip(
    amicomp_bitmap *src, const StripVertex *strip, int count, const float color[4], bool forceOver)
{
    if (!src || !g_comp.target || count < 3 || !amicomp_vertex_supported())
    {
        g_comp.diag.noVertex++;
        return;
    }
    g_comp.diag.strips++;
    float alpha = color[3];
    enum amicomp_op op = AMICOMP_OVER;
    if (forceOver)
    {
        if (g_comp.colorMask == ColorMask_None)
        {
            return;
        }
    }
    else if (!Comp_Operator(&op, &alpha))
    {
        return;
    }
    amicomp_vertex verts[3 * 6];
    int n = 0;
    for (int k = 2; k < count && n + 3 <= int(sizeof(verts) / sizeof(verts[0])); k++)
    {
        for (int j = k - 2; j <= k; j++)
        {
            amicomp_vertex &v = verts[n++];
            Comp_Map(strip[j].x, strip[j].y, &v.x, &v.y);
            v.s = strip[j].s;
            v.t = strip[j].t;
            v.w = 1.f;
        }
    }
    const amicomp_rect clip = Comp_Clip();
    const uint32_t tint = Comp_PackARGB(color[0], color[1], color[2], alpha);
    Comp_CheckResult(amicomp_triangles(src, g_comp.target, verts, uint32_t(n), &clip, tint, op));
}

// an axis-aligned quad: corners (x0,y0)-(x1,y1) sample s0..s1, t0..t1
// (s1 < s0 = mirrored). Unmirrored quads use rectangle mode, the path every
// driver supports; mirrored ones need vertex arrays.
void Comp_DrawRectQuad(
    amicomp_bitmap *src,
    float x0, float y0, float x1, float y1,
    float s0, float t0, float s1, float t1,
    const float color[4])
{
    const bool mirrored = s1 < s0;
    if (!mirrored || !amicomp_vertex_supported())
    {
        if (!src || !g_comp.target)
        {
            return;
        }
        float alpha = color[3];
        enum amicomp_op op = AMICOMP_OVER;
        if (!Comp_Operator(&op, &alpha))
        {
            return;
        }
        const float sa = mirrored ? s1 : s0;
        const float sb = mirrored ? s0 : s1;
        int sx = int(floorf(sa + 0.5f));
        int sy = int(floorf(t0 + 0.5f));
        int sw = int(floorf(sb + 0.5f)) - sx;
        int sh = int(floorf(t1 + 0.5f)) - sy;
        const int bw = int(amicomp_bitmap_width(src));
        const int bh = int(amicomp_bitmap_height(src));
        sx = sx < 0 ? 0 : sx;
        sy = sy < 0 ? 0 : sy;
        sw = (sx + sw > bw) ? bw - sx : sw;
        sh = (sy + sh > bh) ? bh - sy : sh;
        if (sw <= 0 || sh <= 0)
        {
            g_comp.diag.emptySrc++;
            return;
        }
        float dx0, dy0, dx1, dy1;
        Comp_Map(x0, y0, &dx0, &dy0);
        Comp_Map(x1, y1, &dx1, &dy1);
        const amicomp_rect clip = Comp_Clip();
        {
            const float lx = dx0 < dx1 ? dx0 : dx1, rx = dx0 < dx1 ? dx1 : dx0;
            const float ty = dy0 < dy1 ? dy0 : dy1, by = dy0 < dy1 ? dy1 : dy0;
            if (rx <= float(clip.x) || lx >= float(clip.x + clip.w) || by <= float(clip.y) ||
                ty >= float(clip.y + clip.h))
            {
                g_comp.diag.offscreen++;
                return;
            }
        }
        // a scaled source much bigger than the clip (the world map: one
        // 7168x4096 texture, drawn up to 4:1): keep only the source pixels
        // that land inside the clip, so the composite stays inside the
        // driver's coordinate limits
        {
            float l = dx0 < dx1 ? dx0 : dx1, r = dx0 < dx1 ? dx1 : dx0;
            float t = dy0 < dy1 ? dy0 : dy1, b = dy0 < dy1 ? dy1 : dy0;
            const float kx = (r - l) / float(sw), ky = (b - t) / float(sh);
            if (kx > 0.f && ky > 0.f &&
                (l < float(clip.x) || r > float(clip.x + clip.w) || t < float(clip.y) ||
                 b > float(clip.y + clip.h)))
            {
                const int cx0 = std::max(0, int(floorf((float(clip.x) - l) / kx)));
                const int cy0 = std::max(0, int(floorf((float(clip.y) - t) / ky)));
                const int cx1 = std::min(sw, int(ceilf((float(clip.x + clip.w) - l) / kx)));
                const int cy1 = std::min(sh, int(ceilf((float(clip.y + clip.h) - t) / ky)));
                if (cx1 <= cx0 || cy1 <= cy0)
                {
                    g_comp.diag.offscreen++;
                    return;
                }
                const float nl = l + float(cx0) * kx, nt = t + float(cy0) * ky;
                sx += cx0;
                sy += cy0;
                sw = cx1 - cx0;
                sh = cy1 - cy0;
                dx0 = nl;
                dy0 = nt;
                dx1 = nl + float(sw) * kx;
                dy1 = nt + float(sh) * ky;
            }
        }
        g_comp.diag.blits++;
        COMP_TRACE("blit %s src %dx%d (%d,%d %dx%d) -> (%.0f,%.0f)-(%.0f,%.0f) clip %d,%d %dx%d "
                   "op %d a %.2f rgb %.2f %.2f %.2f",
                   Comp_TargetName(), bw, bh, sx, sy, sw, sh, dx0, dy0, dx1, dy1, clip.x, clip.y,
                   clip.w, clip.h, int(op), alpha, color[0], color[1], color[2]);
        const uint32_t tint = Comp_PackARGB(color[0], color[1], color[2], alpha);
        Comp_CheckResult(amicomp_blit(
            src, g_comp.target, sx, sy, sw, sh,
            dx0 < dx1 ? dx0 : dx1, dy0 < dy1 ? dy0 : dy1, fabsf(dx1 - dx0), fabsf(dy1 - dy0),
            &clip, tint, op));
        return;
    }
    const StripVertex strip[4] = {
        { x0, y1, s0, t1 },
        { x1, y1, s1, t1 },
        { x0, y0, s0, t0 },
        { x1, y0, s1, t0 },
    };
    Comp_DrawStrip(src, strip, 4, color, false);
}

void Comp_EnsureBackbuffer()
{
    int w = 0, h = 0;
    if (g_comp.window)
    {
        // SDL's AmigaOS driver reports the Intuition client area in pixels.
        SDL_GetWindowSize(g_comp.window, &w, &h);
    }
    if (w <= 0 || h <= 0)
    {
        return;
    }
    if (g_comp.backbuffer && g_comp.backW == uint32_t(w) && g_comp.backH == uint32_t(h))
    {
        return;
    }
    const bool wasTarget = (g_comp.target == g_comp.backbuffer);
    amicomp_bitmap_destroy(g_comp.backbuffer);
    g_comp.backbuffer = amicomp_bitmap_create(uint32_t(w), uint32_t(h));
    g_comp.backW = g_comp.backbuffer ? uint32_t(w) : 0;
    g_comp.backH = g_comp.backbuffer ? uint32_t(h) : 0;
    if (wasTarget || g_comp.target == nullptr)
    {
        g_comp.target = g_comp.backbuffer;
        g_comp.targetIsWindow = true;
    }
    Info(Renderer, "compositing: backbuffer %dx%d %s", w, h, g_comp.backbuffer ? "ok" : "FAILED");
}

void Comp_ClearTarget(const float color[4])
{
    if (!g_comp.target)
    {
        return;
    }
    const amicomp_rect all = { 0, 0, int32_t(amicomp_bitmap_width(g_comp.target)),
                               int32_t(amicomp_bitmap_height(g_comp.target)) };
    // glClear honours the scissor box, not the viewport
    const amicomp_rect *clip = g_comp.scissor ? &g_comp.scissorRect : nullptr;
    COMP_TRACE("clear %s %.2f %.2f %.2f %.2f scissor %d", Comp_TargetName(), color[0], color[1],
               color[2], color[3], int(g_comp.scissor));
    Comp_CheckResult(amicomp_fill(
        g_comp.target, &all, clip,
        Comp_PackARGB(color[0], color[1], color[2], color[3]), AMICOMP_COPY));
}

void Comp_ResetFrameState()
{
    g_comp.tx = 0.f;
    g_comp.ty = 0.f;
    g_comp.txI = 0;
    g_comp.tyI = 0;
    g_comp.fastTx = true;
    g_comp.blend = false;
    g_comp.alphaTest = true;
    g_comp.drawMode = SDM_NO_COLOR;
}

// XUO_COMP_DUMP=<prefix>: writes the backbuffer to <prefix>-<frame>.ppm at a
// few frame counts, so what the renderer drew can be checked without a
// screen (QEMU guests, remote boards)
void Comp_DumpFrame(uint32_t frame)
{
    static const char *prefix = getenv("XUO_COMP_DUMP");
    if (!prefix || !*prefix || !g_comp.backbuffer)
    {
        return;
    }
    static const uint32_t at[] = { 1, 30, 120, 300, 600, 1200 };
    bool wanted = false;
    for (uint32_t f : at)
    {
        wanted = wanted || (f == frame);
    }
    // past the fixed set: one rolling dump every 300 frames ("-last")
    const bool rolling = !wanted && frame > 1200 && (frame % 300) == 0;
    if (!wanted && !rolling)
    {
        return;
    }
    const uint32_t w = g_comp.backW, h = g_comp.backH;
    std::vector<uint32_t> argb(size_t(w) * h);
    if (!amicomp_bitmap_read(g_comp.backbuffer, 0, 0, w, h, argb.data()))
    {
        return;
    }
    char path[512];
    if (rolling)
    {
        snprintf(path, sizeof(path), "%s-last.ppm", prefix);
    }
    else
    {
        snprintf(path, sizeof(path), "%s-%u.ppm", prefix, unsigned(frame));
    }
    FILE *f = fopen(path, "wb");
    if (!f)
    {
        return;
    }
    fprintf(f, "P6\n%u %u\n255\n", unsigned(w), unsigned(h));
    std::vector<uint8_t> row(size_t(w) * 3);
    for (uint32_t y = 0; y < h; y++)
    {
        for (uint32_t x = 0; x < w; x++)
        {
            const uint32_t p = argb[size_t(y) * w + x];
            row[x * 3 + 0] = uint8_t(p >> 16);
            row[x * 3 + 1] = uint8_t(p >> 8);
            row[x * 3 + 2] = uint8_t(p);
        }
        fwrite(row.data(), 1, row.size(), f);
    }
    fclose(f);
    Info(Renderer, "compositing: frame %u dumped to %s", unsigned(frame), path);
}

void Comp_Present()
{
    Comp_EnsureBackbuffer();
    if (!g_comp.backbuffer || !g_comp.window)
    {
        return;
    }
    void *win = SDL_GetPointerProperty(
        SDL_GetWindowProperties(g_comp.window), "SDL.window.amigaos4.window", nullptr);
    const uint64_t presentT0 = SDL_GetPerformanceCounter();
    {
        static uint64_t lastPresent = 0;
        if (lastPresent != 0)
        {
            g_FrameProfileUs[7] += (presentT0 - lastPresent) * 1000000u / SDL_GetPerformanceFrequency();
        }
        lastPresent = presentT0;
    }
    Comp_CheckResult(amicomp_present(g_comp.backbuffer, win, g_comp.backW, g_comp.backH));
    g_FrameProfileUs[5] +=
        (SDL_GetPerformanceCounter() - presentT0) * 1000000u / SDL_GetPerformanceFrequency();
    Comp_DumpFrame(++g_comp.frames);
    if (g_comp.trace)
    {
        COMP_TRACE("---- end of frame %u", g_comp.frames);
        g_comp.trace = false;
    }
    if ((g_comp.frames % 60) == 0)
    {
        // a new value of ENV:XUO_COMP_TRACE traces the next frame
        static std::string lastTrace;
        char tbuf[64];
        const char *t = amicomp_getvar("XUO_COMP_TRACE", tbuf, sizeof(tbuf)) ? tbuf : nullptr;
        if (t != nullptr && lastTrace != t)
        {
            lastTrace = t;
            g_comp.trace = true;
            g_comp.traceLines = 0;
            Info(Renderer, "trace: ---- start of frame %u", g_comp.frames + 1);
        }
    }

    static const bool stats = getenv("XUO_COMP_STATS") != nullptr;
    if (stats && (g_comp.frames % 60) == 0)
    {
        uint32_t calls = 0, failures = 0, last = 0;
        uint32_t live = 0, peak = 0, liveKiB = 0, peakKiB = 0, rejected = 0;
        amicomp_take_stats(&calls, &failures, &last);
        amicomp_take_memstats(&live, &peak, &liveKiB, &peakKiB, &rejected);
        char line[256];
        snprintf(line, sizeof(line),
                 "compositing: frame %u: %u calls, %u failed (last error %u), %u triangle "
                 "batches rejected over 60 frames; bitmaps %u (%u KiB), peak %u (%u KiB)",
                 g_comp.frames, calls, failures, last, rejected, live, liveKiB, peak, peakKiB);
        Info(Renderer, "%s", line);
        const auto &d = g_comp.diag;
        Info(Renderer,
             "compositing: quads %u (no texture %u), blits %u, strips %u; skipped: op %u, "
             "multiply %u, no triangles %u, empty source %u, off-clip %u",
             d.quads, d.noTexture, d.blits, d.strips, d.opSkip, d.multiply, d.noVertex,
             d.emptySrc, d.offscreen);
        Info(Renderer, "compositing: quads on the integer path %u, float path %u; world on the "
             "CPU %u, not drawable there %u; land layer reused %u, scrolled %u, redrawn %u",
             g_comp.fastQuads, g_comp.slowQuads, g_comp.world.cpuDraws, g_comp.world.skipped,
             g_comp.world.landHits, g_comp.world.landScrolls, g_comp.world.landMisses);
        g_comp.world.landScrolls = 0;
        Info(Renderer, "compositing: world frames unchanged %u, partly redrawn %u, fully "
             "redrawn %u; uploaded %u kpixels; textures created %u, given VRAM %u; texture "
             "memory %u KiB (CPU copies %u KiB)",
             g_comp.world.framesSkipped, g_comp.world.framesPartial, g_comp.world.framesFull,
             unsigned(g_comp.world.uploadPixels / 1000u), g_comp.texCreated,
             g_comp.texMaterialised, Render_TextureMemoryKiB(),
             unsigned(g_comp.cpuTextureBytes >> 10));
        g_comp.world.framesSkipped = g_comp.world.framesPartial = g_comp.world.framesFull = 0;
        g_comp.world.uploadPixels = 0;
        g_comp.texCreated = g_comp.texMaterialised = 0;
        g_comp.world.cpuDraws = g_comp.world.skipped = 0;
        g_comp.world.landHits = g_comp.world.landMisses = 0;
        g_comp.fastQuads = g_comp.slowQuads = 0;
        g_comp.diag = {};
        uint64_t *p = g_FrameProfileUs;
        const uint32_t compUs = amicomp_take_comp_us();
        Info(Renderer,
             "profile ms/frame: whole frame %.1f; DrawQuad %.1f (incl. CompositeTags and CPU "
             "blend); inside CompositeTags %.1f; CPU blend %.1f (%u kpixels); world clear %.1f, "
             "upload %.1f; textures %.1f; present %.1f; world %dx%d %s",
             p[7] / 60000.0, p[6] / 60000.0, compUs / 60000.0, p[1] / 60000.0,
             g_comp.world.pixels / 60000u, p[3] / 60000.0, p[2] / 60000.0, p[4] / 60000.0,
             p[5] / 60000.0, g_comp.world.rect.w, g_comp.world.rect.h,
             g_comp.world.use15 ? "15-bit" : "32-bit");
        g_comp.world.pixels = 0;
        Info(Renderer,
             "profile ms/frame (game): render list %.1f, select %.1f, gump listing %.1f, "
             "prepare %.1f, render %.1f, rest of the loop %.1f",
             p[8] / 60000.0, p[9] / 60000.0, p[10] / 60000.0, p[11] / 60000.0, p[12] / 60000.0,
             (double(p[7]) - double(p[8] + p[9] + p[10] + p[11] + p[12])) / 60000.0);
        Info(Renderer, "profile ms/frame (loading): art/gumps/texmaps %.1f, map blocks %.1f, "
             "animations %.1f; minimap %.1f, gumps prepare %.1f", p[13] / 60000.0, p[14] / 60000.0,
             p[15] / 60000.0, p[16] / 60000.0, p[17] / 60000.0);
        for (int i = 0; i < 20; i++)
        {
            p[i] = 0;
        }
        static const bool serial = getenv("XUO_COMP_SERIAL") != nullptr;
        if (serial)
        {
            amicomp_debug(line);
        }
    }
}

amicomp_bitmap *Comp_MakeDisc(bool gradient)
{
    const int size = 64;
    std::vector<uint32_t> px(size * size);
    const float r = size * 0.5f;
    for (int y = 0; y < size; y++)
    {
        for (int x = 0; x < size; x++)
        {
            const float dx = (x + 0.5f) - r;
            const float dy = (y + 0.5f) - r;
            const float d = sqrtf(dx * dx + dy * dy) / r;
            float a = gradient ? (1.f - d) : (d <= 1.f ? 1.f : 0.f);
            px[y * size + x] = (uint32_t(Comp_Byte(a)) << 24) | 0x00FFFFFFu;
        }
    }
    amicomp_bitmap *bm = amicomp_bitmap_create(size, size);
    if (bm)
    {
        amicomp_bitmap_upload(bm, px.data(), size);
    }
    return bm;
}

} // namespace

void Render_PushScissor(int x, int y, uint32_t w, uint32_t h)
{
    auto cmd = SetScissorCmd{ x, y, w, h };
    s_ScissorList.push_back(cmd);
    RenderDraw_SetScissor(cmd, nullptr);
}

void Render_PopScissor()
{
    if (!s_ScissorList.empty())
    {
        s_ScissorList.pop_back();
    }
    if (s_ScissorList.empty())
    {
        DisableScissorCmd cmd;
        RenderDraw_DisableScissor(cmd, nullptr);
    }
    else
    {
        RenderDraw_SetScissor(s_ScissorList.back(), nullptr);
    }
}

bool RenderDraw_SetTexture(const SetTextureCmd &, RenderState *)
{
    // every draw command carries its texture
    return true;
}

bool RenderDraw_SetFrameBuffer(const SetFrameBufferCmd &cmd, RenderState *state)
{
    const framebuffer_handle_t h = cmd.frameBuffer.handle;
    if (h != RENDER_FRAMEBUFFER_INVALID && h != 0 && h <= g_comp.buffers.size() &&
        g_comp.buffers[h - 1].used)
    {
        g_comp.target = g_comp.buffers[h - 1].bitmap;
        g_comp.targetIsWindow = false;
    }
    else
    {
        Comp_EnsureBackbuffer();
        g_comp.target = g_comp.backbuffer;
        g_comp.targetIsWindow = true;
    }
    if (state)
    {
        state->framebuffer = cmd.frameBuffer;
    }
    COMP_TRACE("framebuffer %u -> %s", unsigned(h), Comp_TargetName());
    return true;
}

struct CompScopeTimer // adds the scope's duration to g_FrameProfileUs[slot]
{
    int slot;
    uint64_t t0 = SDL_GetPerformanceCounter();
    ~CompScopeTimer()
    {
        g_FrameProfileUs[slot] +=
            (SDL_GetPerformanceCounter() - t0) * 1000000u / SDL_GetPerformanceFrequency();
    }
};

// The A1222's e500v2 has no classic FPU: every float instruction, loads and
// stores included, traps into the kernel's emulator (~3.5 us each, measured).
// The per-sprite path below reads floats as raw bits and stays integer.
constexpr uint32_t kFloatOne = 0x3F800000u;

inline uint32_t Comp_FloatBits(const float &f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

// a float in [0,1] (as bits) to 0..255, rounded, integer-only
inline uint32_t Comp_UnitBitsToByte(uint32_t u)
{
    if ((u & 0x80000000u) != 0u)
    {
        return 0;
    }
    const int e = int((u >> 23) & 0xFFu);
    if (e >= 127)
    {
        return 255;
    }
    if (e < 127 - 9)
    {
        return 0;
    }
    const uint64_t m = uint64_t((u & 0x7FFFFFu) | 0x800000u) * 255u;
    const int shift = 23 + (127 - e);
    return uint32_t((m + (uint64_t(1) << (shift - 1))) >> shift);
}

// Comp_Operator with an integer alpha
bool Comp_OperatorInt(enum amicomp_op *op, uint32_t *alpha)
{
    if (g_comp.colorMask == ColorMask_None)
    {
        g_comp.diag.opSkip++;
        return false;
    }
    if (!g_comp.blend)
    {
        *alpha = (*alpha > 0u) ? 255u : 0u;
        *op = g_comp.alphaTest ? AMICOMP_OVER : AMICOMP_COPY;
        if (*alpha == 0u)
        {
            g_comp.diag.opSkip++;
        }
        return *alpha != 0u;
    }
    if (g_comp.blendEq != BlendEquation_Add)
    {
        g_comp.diag.opSkip++;
        return false;
    }
    const BlendFactor s = g_comp.blendSrc;
    const BlendFactor d = g_comp.blendDst;
    if ((s == BlendFactor_One && d == BlendFactor_One) ||
        (s == BlendFactor_SrcAlpha && d == BlendFactor_One) ||
        (s == BlendFactor_SrcColor && d == BlendFactor_OneMinusSrcColor) ||
        (s == BlendFactor_OneMinusSrcAlpha && d == BlendFactor_One))
    {
        *op = AMICOMP_ADD;
        return true;
    }
    if (s == BlendFactor_Zero || s == BlendFactor_DstColor || d == BlendFactor_SrcColor)
    {
        g_comp.diag.multiply++;
        return false;
    }
    *op = AMICOMP_OVER;
    return true;
}

// --- CPU world raster pixel helpers (integer only) ---
inline uint16_t Comp_Argb32To15(uint32_t p)
{
    return uint16_t(((p >> 9) & 0x7C00u) | ((p >> 6) & 0x03E0u) | ((p >> 3) & 0x001Fu));
}

inline uint32_t Comp_15ToArgb32(uint32_t c)
{
    const uint32_t r = (c >> 10) & 0x1Fu, g = (c >> 5) & 0x1Fu, b = c & 0x1Fu;
    return 0xFF000000u | (((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8) |
           ((b << 3) | (b >> 2));
}

// 15-bit blend: R and B in the low half, G moved to the high half, so one
// multiply per operand does all three channels (a5 is 0..32)
inline uint16_t Comp_Blend15(uint32_t s, uint32_t d, uint32_t a5)
{
    const uint32_t xs = (s | (s << 16)) & 0x03E07C1Fu;
    const uint32_t xd = (d | (d << 16)) & 0x03E07C1Fu;
    const uint32_t x = ((xs * a5 + xd * (32u - a5)) >> 5) & 0x03E07C1Fu;
    return uint16_t((x | (x >> 16)) & 0x7FFFu);
}

inline uint16_t Comp_Add15(uint32_t s, uint32_t d, uint32_t a)
{
    uint32_t r = ((d >> 10) & 31u) + ((((s >> 10) & 31u) * a) >> 8);
    uint32_t g = ((d >> 5) & 31u) + ((((s >> 5) & 31u) * a) >> 8);
    uint32_t b = (d & 31u) + (((s & 31u) * a) >> 8);
    return uint16_t(((r > 31u ? 31u : r) << 10) | ((g > 31u ? 31u : g) << 5) | (b > 31u ? 31u : b));
}

// spectral multiply: the scene behind a ghost darkened by a grey from the
// texel's red (GL shader: red*1.5 over ZERO/SRC_COLOR, or red*0.5 over
// ZERO/ONE_MINUS_SRC_COLOR)
inline uint16_t Comp_Spectral15(uint32_t s, uint32_t d, bool special)
{
    const uint32_t r = (s >> 10) & 31u;
    uint32_t k = special ? 31u - (r >> 1) : (r * 3u) >> 1; // 0..31
    k = k > 31u ? 31u : k;
    const uint32_t dr = (((d >> 10) & 31u) * k) / 31u;
    const uint32_t dg = (((d >> 5) & 31u) * k) / 31u;
    const uint32_t db = ((d & 31u) * k) / 31u;
    return uint16_t((dr << 10) | (dg << 5) | db);
}

// Blends a whole texture into the world buffer at target pixel (dx,dy),
// mirrored horizontally when asked. alpha 0..255 scales the texel alpha.
// hue: a 32-entry RGB555 table (Render_CompSetHue) applied to RGB555 art, by
// the texel's red channel; partial: only grey texels take the hue.
void Comp_WorldBlit(const CompTexture &t, int dx, int dy, bool mirror, uint32_t alpha,
                    enum amicomp_op op, const amicomp_rect &clip,
                    const uint16_t *hue = nullptr, bool partial = false)
{
    auto &w = g_comp.world;
    const int w0 = int(t.width), h0 = int(t.height);
    int x0 = dx, y0 = dy, x1 = dx + w0, y1 = dy + h0;
    const int cx0 = std::max(clip.x, w.rect.x), cy0 = std::max(clip.y, w.rect.y);
    const int cx1 = std::min(clip.x + clip.w, w.rect.x + w.rect.w);
    const int cy1 = std::min(clip.y + clip.h, w.rect.y + w.rect.h);
    x0 = std::max(x0, cx0);
    y0 = std::max(y0, cy0);
    x1 = std::min(x1, cx1);
    y1 = std::min(y1, cy1);
    if (x0 >= x1 || y0 >= y1)
    {
        return;
    }
    w.cpuDraws++;
    w.pixels += uint32_t((x1 - x0) * (y1 - y0));
    const bool src16 = !t.cpu16.empty();
    const int step = mirror ? -1 : 1;
    const uint32_t a5full = (alpha + 4u) >> 3; // global alpha in 0..32
    for (int y = y0; y < y1; y++)
    {
        const size_t srow = size_t(y - dy) * size_t(w0);
        const int sx0 = mirror ? (w0 - 1 - (x0 - dx)) : (x0 - dx);
        const size_t drow = size_t(y - w.rect.y) * size_t(w.rect.w) + size_t(x0 - w.rect.x);
        const int n = x1 - x0;
        if (w.use15)
        {
            uint16_t *dp = w.buf16.data() + drow;
            if (op == AMICOMP_SPECTRAL || op == AMICOMP_SPECTRAL_SPECIAL)
            {
                const bool special = op == AMICOMP_SPECTRAL_SPECIAL;
                for (int i = 0; i < n; i++)
                {
                    const int sx = sx0 + i * step;
                    uint32_t c;
                    if (src16)
                    {
                        const uint32_t q = t.cpu16[srow + sx];
                        if ((q & 0x8000u) == 0u)
                            continue;
                        c = q & 0x7FFFu;
                    }
                    else
                    {
                        const uint32_t p = t.cpu[srow + sx];
                        if ((p >> 24) < 128u)
                            continue;
                        c = Comp_Argb32To15(p);
                    }
                    dp[i] = Comp_Spectral15(c, dp[i], special);
                }
                continue;
            }
            if (src16 && hue != nullptr)
            {
                const uint16_t *sp = t.cpu16.data() + srow + sx0;
                for (int i = 0; i < n; i++, sp += step)
                {
                    const uint32_t p = *sp;
                    if (op != AMICOMP_COPY && (p & 0x8000u) == 0u)
                        continue;
                    uint32_t c = p & 0x7FFFu;
                    const uint32_t r = c >> 10;
                    if (!partial || (r == ((c >> 5) & 31u) && r == (c & 31u)))
                        c = hue[r];
                    if (op == AMICOMP_COPY || (op == AMICOMP_OVER && alpha == 255u))
                        dp[i] = uint16_t(c);
                    else if (op == AMICOMP_OVER)
                        dp[i] = Comp_Blend15(c, dp[i], a5full);
                    else
                        dp[i] = Comp_Add15(c, dp[i], alpha);
                }
            }
            else if (src16)
            {
                const uint16_t *sp = t.cpu16.data() + srow + sx0;
                if (op == AMICOMP_COPY)
                {
                    for (int i = 0; i < n; i++, sp += step)
                        dp[i] = uint16_t(*sp & 0x7FFFu);
                }
                else if (op == AMICOMP_OVER && alpha == 255u)
                {
                    // UO art: 1-bit alpha - skip or store, the destination is never read
                    for (int i = 0; i < n; i++, sp += step)
                    {
                        const uint32_t p = *sp;
                        if ((p & 0x8000u) != 0u)
                            dp[i] = uint16_t(p & 0x7FFFu);
                    }
                }
                else if (op == AMICOMP_OVER)
                {
                    for (int i = 0; i < n; i++, sp += step)
                    {
                        const uint32_t p = *sp;
                        if ((p & 0x8000u) != 0u)
                            dp[i] = Comp_Blend15(p & 0x7FFFu, dp[i], a5full);
                    }
                }
                else
                {
                    for (int i = 0; i < n; i++, sp += step)
                    {
                        const uint32_t p = *sp;
                        if ((p & 0x8000u) != 0u)
                            dp[i] = Comp_Add15(p & 0x7FFFu, dp[i], alpha);
                    }
                }
            }
            else
            {
                const uint32_t *sp = t.cpu.data() + srow + sx0;
                for (int i = 0; i < n; i++, sp += step)
                {
                    const uint32_t p = *sp;
                    const uint32_t c = Comp_Argb32To15(p);
                    if (op == AMICOMP_COPY)
                    {
                        dp[i] = uint16_t(c);
                        continue;
                    }
                    const uint32_t a = ((p >> 24) * alpha + 128u) >> 8;
                    if (a == 0u)
                        continue;
                    if (op == AMICOMP_ADD)
                        dp[i] = Comp_Add15(c, dp[i], a);
                    else
                        dp[i] = a >= 252u ? uint16_t(c) : Comp_Blend15(c, dp[i], (a + 4u) >> 3);
                }
            }
            continue;
        }
        // 32-bit fallback buffer
        uint32_t *dp = w.buf.data() + drow;
        for (int i = 0; i < n; i++)
        {
            const int sx = sx0 + i * step;
            uint32_t p;
            if (src16)
            {
                const uint32_t q = t.cpu16[srow + sx];
                p = (q & 0x8000u) ? Comp_15ToArgb32(q) : 0u;
            }
            else
            {
                p = t.cpu[srow + sx];
            }
            uint32_t a = p >> 24;
            if (op == AMICOMP_COPY)
            {
                dp[i] = p | 0xFF000000u;
                continue;
            }
            a = (a * alpha + 128u) >> 8;
            if (a == 0u)
                continue;
            const uint32_t d = dp[i];
            if (op == AMICOMP_ADD)
            {
                uint32_t r = ((d >> 16) & 0xFF) + ((((p >> 16) & 0xFF) * a) >> 8);
                uint32_t g = ((d >> 8) & 0xFF) + ((((p >> 8) & 0xFF) * a) >> 8);
                uint32_t b = (d & 0xFF) + (((p & 0xFF) * a) >> 8);
                dp[i] = 0xFF000000u | ((r > 255u ? 255u : r) << 16) | ((g > 255u ? 255u : g) << 8) |
                        (b > 255u ? 255u : b);
                continue;
            }
            if (a >= 255u)
            {
                dp[i] = p | 0xFF000000u;
                continue;
            }
            const uint32_t ia = 255u - a;
            const uint32_t rb =
                (((p & 0x00FF00FFu) * a + (d & 0x00FF00FFu) * ia + 0x00800080u) >> 8) & 0x00FF00FFu;
            const uint32_t g =
                (((p & 0x0000FF00u) * a + (d & 0x0000FF00u) * ia + 0x00008000u) >> 8) & 0x0000FF00u;
            dp[i] = 0xFF000000u | rb | g;
        }
    }
}

// The 32-entry RGB555 table of a UO hue (a small cache: a frame uses a few)
const uint16_t *Comp_HueLut(uint16_t hue)
{
    static uint16_t s_for[16] = {};
    static uint16_t s_lut[16][32];
    const uint32_t slot = (hue ^ (hue >> 4)) & 15u;
    if (s_for[slot] != hue)
    {
        for (uint32_t r = 0; r < 32u; r++)
        {
            s_lut[slot][r] = uint16_t(uo_hue_get_color16(uint16_t(r << 10), hue) & 0x7FFFu);
        }
        s_for[slot] = hue;
    }
    return s_lut[slot];
}

// The hue table for a colourising draw mode, or nullptr. partial: the mode
// only hues grey texels.
const uint16_t *Comp_HueFor(int mode, bool *partial)
{
    *partial = (mode == SDM_PARTIAL_HUE);
    if (g_comp.hue == 0u || (mode != SDM_COLORED && mode != SDM_PARTIAL_HUE &&
                             mode != SDM_LAND_COLORED))
    {
        return nullptr;
    }
    return Comp_HueLut(g_comp.hue);
}

// FNV-1a over the fields of a recorded sprite that decide its pixels
template <typename D>
void Comp_WorldDrawHash(D &d)
{
    const uint32_t f[] = { uint32_t(d.dx), uint32_t(d.dy), d.gen, d.alpha, d.hue,
                           uint32_t(d.op) | (uint32_t(d.flags) << 8), uint32_t(d.r.x),
                           uint32_t(d.r.y), uint32_t(d.r.w), uint32_t(d.r.h) };
    uint32_t h = 2166136261u;
    for (uint32_t v : f)
    {
        h = (h ^ v) * 16777619u;
    }
    d.hash = h;
}

// Damage tracking (g_comp.world.record): one sprite of the world pass, kept
// for Render_CompWorldEnd. Drawn there only where it or its neighbours changed.
void Comp_WorldRecord(CompTexture *tex, int dx, int dy, bool mirror, uint32_t alpha,
                      enum amicomp_op op, const amicomp_rect &clip, uint16_t hue, bool partial)
{
    auto &w = g_comp.world;
    const int x0 = std::max({ dx, clip.x, w.rect.x });
    const int y0 = std::max({ dy, clip.y, w.rect.y });
    const int x1 = std::min({ dx + int(tex->width), clip.x + clip.w, w.rect.x + w.rect.w });
    const int y1 = std::min({ dy + int(tex->height), clip.y + clip.h, w.rect.y + w.rect.h });
    if (x0 >= x1 || y0 >= y1)
    {
        return;
    }
    decltype(w.draws)::value_type d;
    d.r = { x0, y0, x1 - x0, y1 - y0 };
    d.clip = clip;
    d.dx = dx;
    d.dy = dy;
    d.handle = uint32_t(tex - g_comp.textures.data()) + 1u;
    d.gen = tex->gen;
    d.alpha = alpha;
    d.hue = hue;
    d.op = uint8_t(op);
    d.flags = uint8_t((mirror ? 1u : 0u) | (partial ? 2u : 0u));
    Comp_WorldDrawHash(d);
    w.draws.push_back(d);
}

// The common sprite: whole texture, unscaled, at a 1:1 integer view, colour c
// (resolved, as float bits only) or alphaOverride >= 0. Returns false to send
// anything else down the float path.
bool Comp_SpriteCore(CompTexture *tex, int x, int y, bool mirror, const float4 &c, int alphaOverride)
{
    if (!g_comp.fastView || !g_comp.fastTx || !g_comp.target)
    {
        return false;
    }
    const bool toWorld = g_comp.world.active && g_comp.target == g_comp.backbuffer;
    if (mirror && amicomp_vertex_supported() && !toWorld)
    {
        return false;
    }
    if (toWorld && tex->cpu.empty() && tex->cpu16.empty())
    {
        g_comp.world.skipped++; // no CPU copy (a framebuffer texture): not drawable here
        return true;
    }
    if (alphaOverride < 0 && memcmp(&c, &g_ColorInvalid, sizeof(float4)) == 0)
    {
        return false;
    }
    int mode = g_comp.drawMode;
    if (mode >= SDM_CHECKTRANS_BASE)
    {
        mode -= SDM_CHECKTRANS_BASE;
    }
    // GPU blits on tinting hardware: only the untinted white case is integer-only.
    // The CPU world raster hues RGB555 art itself and ignores the RGB tint.
    if (!toWorld && amicomp_tint_supported() &&
        (mode != SDM_NO_COLOR ||
         (alphaOverride < 0 && (Comp_FloatBits(c.rgba[0]) != kFloatOne ||
                                Comp_FloatBits(c.rgba[1]) != kFloatOne ||
                                Comp_FloatBits(c.rgba[2]) != kFloatOne))))
    {
        return false;
    }
    uint32_t alpha = alphaOverride >= 0 ? uint32_t(alphaOverride)
                                        : Comp_UnitBitsToByte(Comp_FloatBits(c.rgba[3]));
    bool partial = false;
    const uint16_t *hue = toWorld ? Comp_HueFor(mode, &partial) : nullptr;
    g_comp.drawMode = SDM_NO_COLOR;
    g_comp.diag.quads++;
    g_comp.fastQuads++;
    enum amicomp_op op = AMICOMP_OVER;
    if (toWorld && g_comp.blend && g_comp.blendSrc == BlendFactor_Zero &&
        (mode == SDM_SPECTRAL || mode == SDM_SPECIAL_SPECTRAL))
    {
        // the CPU world raster does the spectral multiply itself
        op = mode == SDM_SPECIAL_SPECTRAL ? AMICOMP_SPECTRAL_SPECIAL : AMICOMP_SPECTRAL;
        hue = nullptr;
    }
    else if (!Comp_OperatorInt(&op, &alpha))
    {
        return true;
    }
    const int dx = x + g_comp.txI + g_comp.fastOffX;
    const int dy = y + g_comp.tyI + g_comp.fastOffY;
    const amicomp_rect clip = Comp_Clip();
    const int w = int(tex->width), h = int(tex->height);
    if (dx + w <= clip.x || dx >= clip.x + clip.w || dy + h <= clip.y || dy >= clip.y + clip.h)
    {
        g_comp.diag.offscreen++;
        return true;
    }
    if (toWorld)
    {
        if (g_comp.world.record)
        {
            Comp_WorldRecord(tex, dx, dy, mirror, alpha, op, clip, hue ? g_comp.hue : 0, partial);
            return true;
        }
        CompScopeTimer blendTimer{ 1 };
        const auto &w = g_comp.world;
        if (w.landStrips == 0)
        {
            Comp_WorldBlit(*tex, dx, dy, mirror, alpha, op, clip, hue, partial);
            return true;
        }
        for (int i = 0; i < w.landStrips; i++)
        {
            const amicomp_rect &st = w.landStrip[i];
            const int x0 = std::max(clip.x, st.x), y0 = std::max(clip.y, st.y);
            const int x1 = std::min(clip.x + clip.w, st.x + st.w);
            const int y1 = std::min(clip.y + clip.h, st.y + st.h);
            if (x0 < x1 && y0 < y1)
            {
                Comp_WorldBlit(*tex, dx, dy, mirror, alpha, op, { x0, y0, x1 - x0, y1 - y0 }, hue,
                               partial);
            }
        }
        return true;
    }
    amicomp_bitmap *srcBm = Comp_TexBitmap(tex);
    if (srcBm == nullptr)
    {
        return true;
    }
    g_comp.diag.blits++;
    COMP_TRACE("fast %s %dx%d at %d,%d op %d a %u", Comp_TargetName(), w, h, dx, dy, int(op), alpha);
    Comp_CheckResult(amicomp_blit_1to1(srcBm, g_comp.target, 0, 0, w, h, dx, dy, &clip,
                                       (alpha << 24) | 0xFFFFFFu, op));
    return true;
}

bool Comp_DrawQuadFast(const DrawQuadCmd &cmd, const RenderState *state, CompTexture *tex)
{
    if (Comp_FloatBits(cmd.u) != kFloatOne || Comp_FloatBits(cmd.v) != kFloatOne ||
        Comp_FloatBits(cmd.v0) != 0u || cmd.width != tex->width || cmd.height != tex->height)
    {
        return false;
    }
    const float4 &c =
        (memcmp(&cmd.color, &g_ColorInvalid, sizeof(float4)) != 0 || state == nullptr) ?
            cmd.color :
            state->color;
    return Comp_SpriteCore(tex, cmd.x, cmd.y, cmd.mirrored, c, -1);
}

bool RenderDraw_DrawQuad(const DrawQuadCmd &cmd, RenderState *state)
{
    CompScopeTimer quadTimer{ 6 };
    CompTexture *tex = Comp_Texture(cmd.texture);
    if (tex != nullptr && Comp_DrawQuadFast(cmd, state, tex))
    {
        return true;
    }
    g_comp.slowQuads++;
    if (g_comp.world.active && g_comp.target == g_comp.backbuffer)
    {
        g_comp.world.skipped++;
        return true;
    }
    float color[4];
    Comp_Color(cmd.color, state, g_comp.drawMode, color);
    g_comp.drawMode = SDM_NO_COLOR;
    g_comp.diag.quads++;
    if (!tex || cmd.width == 0 || cmd.height == 0)
    {
        g_comp.diag.noTexture++;
        return true;
    }

    const float W = float(cmd.width);
    const float H = float(cmd.height);
    const float U = cmd.u;
    const float V = cmd.v;
    const float X = float(cmd.x);
    const float Y = float(cmd.y);
    const float texW = float(tex->width);
    const float texH = float(tex->height);

    // GL samples with GL_REPEAT: u/v above 1 tile the texture (gump
    // backgrounds). Vertex mode does not wrap, so tile on the CPU.
    const bool tiled = (U > 1.001f || V > 1.001f);
    if (!tiled)
    {
        const float s0 = 0.f, s1 = U * texW;
        const float t0 = cmd.v0 * texH, t1 = (cmd.v0 + V) * texH;
        if (cmd.mirrored)
        {
            Comp_DrawRectQuad(Comp_TexBitmap(tex), X, Y, X + W, Y + H, s1, t0, s0, t1, color);
        }
        else
        {
            Comp_DrawRectQuad(Comp_TexBitmap(tex), X, Y, X + W, Y + H, s0, t0, s1, t1, color);
        }
        return true;
    }

    const int nx = int(ceilf(U));
    const int ny = int(ceilf(V));
    if (nx <= 0 || ny <= 0 || nx * ny > 4096)
    {
        return true;
    }
    for (int j = 0; j < ny; j++)
    {
        const float va = float(j);
        const float vb = (float(j + 1) < V) ? float(j + 1) : V;
        const float y0 = Y + H * va / V;
        const float y1 = Y + H * vb / V;
        const float t1 = (vb - va) * texH;
        for (int i = 0; i < nx; i++)
        {
            const float ua = float(i);
            const float ub = (float(i + 1) < U) ? float(i + 1) : U;
            float x0 = X + W * ua / U;
            float x1 = X + W * ub / U;
            const float s1 = (ub - ua) * texW;
            if (cmd.mirrored)
            {
                const float m0 = X + W - (x1 - X);
                const float m1 = X + W - (x0 - X);
                Comp_DrawRectQuad(Comp_TexBitmap(tex), m0, y0, m1, y1, s1, 0.f, 0.f, t1, color);
            }
            else
            {
                Comp_DrawRectQuad(Comp_TexBitmap(tex), x0, y0, x1, y1, 0.f, 0.f, s1, t1, color);
            }
        }
    }
    return true;
}

bool RenderDraw_DrawRotatedQuad(const DrawRotatedQuadCmd &cmd, RenderState *state)
{
    CompTexture *tex = Comp_Texture(cmd.texture);
    float color[4];
    Comp_Color(cmd.color, state, g_comp.drawMode, color);
    g_comp.drawMode = SDM_NO_COLOR;
    if (!tex)
    {
        return true;
    }
    const float ox = float(cmd.x);
    const float oy = float(cmd.y - int(cmd.height));
    const float w = float(cmd.width);
    const float h = float(cmd.height);
    const float rad = cmd.angle * float(XUO_M_PI) / 180.f;
    const float c = cosf(rad);
    const float s = sinf(rad);
    const float su = cmd.u * float(tex->width);
    const float tv = cmd.v * float(tex->height);
    auto rot = [&](float lx, float ly, float ts, float tt) {
        return StripVertex{ ox + lx * c - ly * s, oy + lx * s + ly * c, ts, tt };
    };
    const StripVertex strip[4] = {
        rot(0.f, h, 0.f, tv),
        rot(w, h, su, tv),
        rot(0.f, 0.f, 0.f, 0.f),
        rot(w, 0.f, su, 0.f),
    };
    Comp_DrawStrip(Comp_TexBitmap(tex), strip, 4, color, false);
    return true;
}

bool RenderDraw_DrawCharacterSitting(const DrawCharacterSittingCmd &cmd, RenderState *state)
{
    CompTexture *tex = Comp_Texture(cmd.texture);
    float color[4];
    Comp_Color(g_ColorWhite, state, g_comp.drawMode, color);
    g_comp.drawMode = SDM_NO_COLOR;
    if (!tex)
    {
        return true;
    }
    static const float off = 8.0f;
    const float x = float(cmd.x);
    const float y = float(cmd.y);
    const float width = float(cmd.width);
    const float height = float(cmd.height);
    const float tw = float(tex->width);
    const float th = float(tex->height);
    const float h03 = height * cmd.h3mod;
    const float h06 = height * cmd.h6mod;
    const float h09 = height * cmd.h9mod;
    const float wOff = width + off;

    // the GL1 strip, in the same vertex order
    StripVertex strip[8];
    int n = 0;
    auto add = [&](float u, float v, float vx, float vy) {
        strip[n++] = StripVertex{ x + vx, y + vy, u * tw, v * th };
    };
    if (cmd.mirror)
    {
        if (cmd.h3mod != 0.0f)
        {
            add(0.f, 0.f, width, 0.f);
            add(1.f, 0.f, 0.f, 0.f);
            add(0.f, cmd.h3mod, width, h03);
            add(1.f, cmd.h3mod, 0.f, h03);
        }
        if (cmd.h6mod != 0.0f)
        {
            if (cmd.h3mod == 0.0f)
            {
                add(0.f, 0.f, width, 0.f);
                add(1.f, 0.f, 0.f, 0.f);
            }
            add(0.f, cmd.h6mod, wOff, h06);
            add(1.f, cmd.h6mod, off, h06);
        }
        if (cmd.h9mod != 0.0f)
        {
            if (cmd.h6mod == 0.0f)
            {
                add(0.f, 0.f, wOff, 0.f);
                add(1.f, 0.f, off, 0.f);
            }
            add(0.f, 1.f, wOff, h09);
            add(1.f, 1.f, off, h09);
        }
    }
    else
    {
        if (cmd.h3mod != 0.0f)
        {
            add(0.f, 0.f, off, 0.f);
            add(1.f, 0.f, wOff, 0.f);
            add(0.f, cmd.h3mod, off, h03);
            add(1.f, cmd.h3mod, wOff, h03);
        }
        if (cmd.h6mod != 0.0f)
        {
            if (cmd.h3mod == 0.0f)
            {
                add(0.f, 0.f, off, 0.f);
                add(1.f, 0.f, width + off, 0.f);
            }
            add(0.f, cmd.h6mod, 0.f, h06);
            add(1.f, cmd.h6mod, width, h06);
        }
        if (cmd.h9mod != 0.0f)
        {
            if (cmd.h6mod == 0.0f)
            {
                add(0.f, 0.f, 0.f, 0.f);
                add(1.f, 0.f, width, 0.f);
            }
            add(0.f, 1.f, 0.f, h09);
            add(1.f, 1.f, width, h09);
        }
    }
    Comp_DrawStrip(Comp_TexBitmap(tex), strip, n, color, false);
    return true;
}

// One affine-textured triangle of a sloped land tile into the world buffer
// (integer only). Vertices in target pixels, uv in texels.
struct CompTriVertex
{
    int x, y, u, v;
    int l; // brightness, 256 = 1.0
};

void Comp_WorldTri(const CompTexture &t, const CompTriVertex &a, const CompTriVertex &b,
                   const CompTriVertex &c, const amicomp_rect &clip, const uint16_t *hue)
{
    auto &w = g_comp.world;
    const int64_t area = int64_t(b.x - a.x) * (c.y - a.y) - int64_t(c.x - a.x) * (b.y - a.y);
    if (area == 0)
    {
        return;
    }
    const int cx0 = std::max(clip.x, w.rect.x), cy0 = std::max(clip.y, w.rect.y);
    const int cx1 = std::min(clip.x + clip.w, w.rect.x + w.rect.w);
    const int cy1 = std::min(clip.y + clip.h, w.rect.y + w.rect.h);
    const int x0 = std::max(std::min({ a.x, b.x, c.x }), cx0);
    const int x1 = std::min(std::max({ a.x, b.x, c.x }) + 1, cx1);
    const int y0 = std::max(std::min({ a.y, b.y, c.y }), cy0);
    const int y1 = std::min(std::max({ a.y, b.y, c.y }) + 1, cy1);
    if (x0 >= x1 || y0 >= y1)
    {
        return;
    }
    // uv gradients in 16.16
    const int64_t dudx = ((int64_t(b.u - a.u) * (c.y - a.y) - int64_t(c.u - a.u) * (b.y - a.y)) << 16) / area;
    const int64_t dudy = ((int64_t(c.u - a.u) * (b.x - a.x) - int64_t(b.u - a.u) * (c.x - a.x)) << 16) / area;
    const int64_t dvdx = ((int64_t(b.v - a.v) * (c.y - a.y) - int64_t(c.v - a.v) * (b.y - a.y)) << 16) / area;
    const int64_t dvdy = ((int64_t(c.v - a.v) * (b.x - a.x) - int64_t(b.v - a.v) * (c.x - a.x)) << 16) / area;
    // Gouraud brightness (sloped land lighting), skipped when all corners are 1.0
    const bool lit = a.l != 256 || b.l != 256 || c.l != 256;
    const int64_t dldx = lit ? ((int64_t(b.l - a.l) * (c.y - a.y) - int64_t(c.l - a.l) * (b.y - a.y)) << 16) / area : 0;
    const int64_t dldy = lit ? ((int64_t(c.l - a.l) * (b.x - a.x) - int64_t(b.l - a.l) * (c.x - a.x)) << 16) / area : 0;
    const int sgn = area > 0 ? 1 : -1;
    const int tw = int(t.width), th = int(t.height);
    const bool src16 = !t.cpu16.empty();
    w.cpuDraws++;
    for (int y = y0; y < y1; y++)
    {
        // edge functions at (x0, y), stepped along the row
        int e0 = ((b.x - a.x) * (y - a.y) - (b.y - a.y) * (x0 - a.x)) * sgn;
        int e1 = ((c.x - b.x) * (y - b.y) - (c.y - b.y) * (x0 - b.x)) * sgn;
        int e2 = ((a.x - c.x) * (y - c.y) - (a.y - c.y) * (x0 - c.x)) * sgn;
        const int s0 = -(b.y - a.y) * sgn, s1 = -(c.y - b.y) * sgn, s2 = -(a.y - c.y) * sgn;
        int64_t u = (int64_t(a.u) << 16) + dudx * (x0 - a.x) + dudy * (y - a.y);
        int64_t v = (int64_t(a.v) << 16) + dvdx * (x0 - a.x) + dvdy * (y - a.y);
        int64_t l = (int64_t(a.l) << 16) + dldx * (x0 - a.x) + dldy * (y - a.y);
        const size_t drow = size_t(y - w.rect.y) * size_t(w.rect.w) + size_t(x0 - w.rect.x);
        for (int x = x0; x < x1; x++, e0 += s0, e1 += s1, e2 += s2, u += dudx, v += dvdx, l += dldx)
        {
            // each edge function times the winding sign is >= 0 inside
            if (e0 < 0 || e1 < 0 || e2 < 0)
            {
                continue;
            }
            int tu = int(u >> 16), tv = int(v >> 16);
            tu = tu < 0 ? 0 : (tu >= tw ? tw - 1 : tu);
            tv = tv < 0 ? 0 : (tv >= th ? th - 1 : tv);
            const size_t si = size_t(tv) * size_t(tw) + size_t(tu);
            uint32_t c15 = src16 ? (t.cpu16[si] & 0x7FFFu) : Comp_Argb32To15(t.cpu[si]);
            if (hue != nullptr)
            {
                c15 = hue[c15 >> 10];
            }
            if (lit)
            {
                int k = int(l >> 16);
                k = k < 0 ? 0 : (k > 256 ? 256 : k);
                const uint32_t r = (((c15 >> 10) & 31u) * uint32_t(k)) >> 8;
                const uint32_t g = (((c15 >> 5) & 31u) * uint32_t(k)) >> 8;
                const uint32_t b5 = ((c15 & 31u) * uint32_t(k)) >> 8;
                c15 = (r << 10) | (g << 5) | b5;
            }
            const size_t di = drow + size_t(x - x0);
            if (w.use15)
            {
                w.buf16[di] = uint16_t(c15);
            }
            else
            {
                w.buf[di] = Comp_15ToArgb32(c15 | 0x8000u);
            }
            w.pixels++;
        }
    }
}

// Sloped land in the CPU world pass: the tile's two triangles, clipped to the
// land strips while the layer scrolls. False: not a world draw.
bool Comp_WorldLandTile(CompTexture *tex, int cx, int cy, int rx, int ry, int rw, int rh, int drawMode,
                        const uint16_t *light)
{
    auto &w = g_comp.world;
    if (!w.active || g_comp.target != g_comp.backbuffer || !g_comp.fastView || !g_comp.fastTx)
    {
        return false;
    }
    if (w.record || (tex->cpu16.empty() && tex->cpu.empty()))
    {
        return true; // land is drawn before the objects; nothing to draw here
    }
    int mode = drawMode;
    if (mode >= SDM_CHECKTRANS_BASE)
    {
        mode -= SDM_CHECKTRANS_BASE;
    }
    bool partial = false;
    const uint16_t *hue = Comp_HueFor(mode, &partial);
    const int X = cx - 22 + g_comp.txI + g_comp.fastOffX;
    const int Y = cy - 22 + g_comp.tyI + g_comp.fastOffY;
    const int tw = int(tex->width), th = int(tex->height);
    // light: top, right, bottom, left (the GL normals' order)
    const CompTriVertex top = { X + 22, Y - rx, 0, 0, light ? int(light[0]) : 256 };
    const CompTriVertex left = { X, Y + 22 - ry, 0, th, light ? int(light[3]) : 256 };
    const CompTriVertex right = { X + 44, Y + 22 - rh, tw, 0, light ? int(light[1]) : 256 };
    const CompTriVertex bottom = { X + 22, Y + 44 - rw, tw, th, light ? int(light[2]) : 256 };
    const amicomp_rect clip = Comp_Clip();
    CompScopeTimer blendTimer{ 1 };
    const int n = w.landStrips == 0 ? 1 : w.landStrips;
    for (int i = 0; i < n; i++)
    {
        amicomp_rect c = clip;
        if (w.landStrips != 0)
        {
            const amicomp_rect &st = w.landStrip[i];
            const int x0 = std::max(clip.x, st.x), y0 = std::max(clip.y, st.y);
            const int x1 = std::min(clip.x + clip.w, st.x + st.w);
            const int y1 = std::min(clip.y + clip.h, st.y + st.h);
            if (x0 >= x1 || y0 >= y1)
            {
                continue;
            }
            c = { x0, y0, x1 - x0, y1 - y0 };
        }
        Comp_WorldTri(*tex, top, left, right, c, hue);
        Comp_WorldTri(*tex, left, right, bottom, c, hue);
    }
    return true;
}

// the GPU (float) tile, kept out of line: the e500v2 traps every FPU
// instruction, and an inlined copy saves FPU registers on the CPU path too
__attribute__((noinline)) bool Comp_DrawLandTileGpu(
    const DrawLandTileCmd &cmd, RenderState *state, CompTexture *tex);

bool RenderDraw_DrawLandTile(const DrawLandTileCmd &cmd, RenderState *state)
{
    CompTexture *tex = Comp_Texture(cmd.texture);
    if (tex != nullptr && Comp_WorldLandTile(tex, cmd.x, cmd.y, cmd.rect.x, cmd.rect.y,
                                             cmd.rect.w, cmd.rect.h, cmd.drawMode, nullptr))
    {
        g_comp.drawMode = SDM_NO_COLOR;
        return true;
    }
    return Comp_DrawLandTileGpu(cmd, state, tex);
}

bool Comp_DrawLandTileGpu(const DrawLandTileCmd &cmd, RenderState *state, CompTexture *tex)
{
    float color[4];
    Comp_Color(g_ColorWhite, state, cmd.drawMode, color);
    g_comp.drawMode = SDM_NO_COLOR;
    if (!tex)
    {
        return true;
    }
    const float tx = cmd.x - 22.0f;
    const float ty = cmd.y - 22.0f;
    const auto &rc = cmd.rect;
    const float tw = float(tex->width);
    const float th = float(tex->height);
    const StripVertex strip[4] = {
        { tx + 22.f, ty - float(rc.x), 0.f, 0.f },       // ^
        { tx + 0.f, ty + 22.f - float(rc.y), 0.f, th },  // <
        { tx + 44.f, ty + 22.f - float(rc.h), tw, 0.f }, // >
        { tx + 22.f, ty + 44.f - float(rc.w), tw, th },  // v
    };
    Comp_DrawStrip(Comp_TexBitmap(tex), strip, 4, color, false);
    return true;
}

bool RenderDraw_DrawShadow(const DrawShadowCmd &cmd, RenderState *)
{
    CompTexture *tex = Comp_Texture(cmd.texture);
    g_comp.drawMode = SDM_NO_COLOR;
    if (!tex || cmd.width == 0)
    {
        return true;
    }
    // GL1: glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA) with alpha 0.4 darkens
    // the ground to 60% through the silhouette - black at 40% over it
    const float width = float(cmd.width);
    const float height = cmd.height / 2.0f;
    const float ratio = height / width;
    const float ox = float(cmd.x);
    const float oy = float(cmd.y) + height * 0.75f;
    const float tw = float(tex->width);
    const float th = float(tex->height);
    StripVertex strip[4];
    if (cmd.mirror)
    {
        strip[0] = { ox + width, oy + height, 0.f, th };
        strip[1] = { ox, oy + height, tw, th };
        strip[2] = { ox + width * (ratio + 1.0f), oy, 0.f, 0.f };
        strip[3] = { ox + width * ratio, oy, tw, 0.f };
    }
    else
    {
        strip[0] = { ox, oy + height, 0.f, th };
        strip[1] = { ox + width, oy + height, tw, th };
        strip[2] = { ox + width * ratio, oy, 0.f, 0.f };
        strip[3] = { ox + width * (ratio + 1.0f), oy, tw, 0.f };
    }
    const float black[4] = { 0.f, 0.f, 0.f, 0.4f };
    Comp_DrawStrip(Comp_TexBitmap(tex), strip, 4, black, true);
    if (!cmd.keepBlend)
    {
        g_comp.blend = false;
    }
    else
    {
        g_comp.blend = true;
        g_comp.blendSrc = BlendFactor_SrcAlpha;
        g_comp.blendDst = BlendFactor_OneMinusSrcAlpha;
    }
    return true;
}

bool RenderDraw_DrawCircle(const DrawCircleCmd &cmd, RenderState *state)
{
    amicomp_bitmap *&disc = cmd.gradientMode != 0 ? g_comp.discGradient : g_comp.discSolid;
    if (!disc)
    {
        disc = Comp_MakeDisc(cmd.gradientMode != 0);
    }
    if (!disc || cmd.radius <= 0.f)
    {
        return true;
    }
    float color[4] = { 1.f, 1.f, 1.f, 1.f };
    if (state)
    {
        for (int i = 0; i < 4; i++)
        {
            color[i] = state->color[i];
        }
    }
    const float r = cmd.radius;
    const float cx = float(cmd.x);
    const float cy = float(cmd.y);
    Comp_DrawRectQuad(disc, cx - r, cy - r, cx + r, cy + r, 0.f, 0.f, 64.f, 64.f, color);
    return true;
}

bool RenderDraw_DrawUntexturedQuad(const DrawUntexturedQuadCmd &cmd, RenderState *state)
{
    COMP_TRACE("untextured %s %d,%d %ux%u", Comp_TargetName(), cmd.x, cmd.y, cmd.width, cmd.height);
    float color[4];
    Comp_Color(cmd.color, state, g_comp.drawMode, color);
    if (!g_comp.target)
    {
        return true;
    }
    float alpha = color[3];
    enum amicomp_op op = AMICOMP_OVER;
    if (!Comp_Operator(&op, &alpha))
    {
        return true;
    }
    float x0, y0, x1, y1;
    Comp_Map(float(cmd.x), float(cmd.y), &x0, &y0);
    Comp_Map(float(cmd.x + int(cmd.width)), float(cmd.y + int(cmd.height)), &x1, &y1);
    const int ix0 = int(floorf((x0 < x1 ? x0 : x1) + 0.5f));
    const int iy0 = int(floorf((y0 < y1 ? y0 : y1) + 0.5f));
    const int ix1 = int(floorf((x0 < x1 ? x1 : x0) + 0.5f));
    const int iy1 = int(floorf((y0 < y1 ? y1 : y0) + 0.5f));
    const amicomp_rect rect = { ix0, iy0, ix1 - ix0, iy1 - iy0 };
    const amicomp_rect clip = Comp_Clip();
    Comp_CheckResult(amicomp_fill(
        g_comp.target, &rect, &clip, Comp_PackARGB(color[0], color[1], color[2], alpha), op));
    return true;
}

bool RenderDraw_DrawLine(const DrawLineCmd &cmd, RenderState *state)
{
    const float4 &c = state ? RenderState_ResolveColor(cmd.color, state) : cmd.color;
    float color[4] = { c[0], c[1], c[2], c[3] };
    if (!g_comp.white)
    {
        g_comp.white = amicomp_bitmap_create(1, 1);
        const uint32_t white = 0xFFFFFFFFu;
        amicomp_bitmap_upload(g_comp.white, &white, 1);
    }
    // GL1 blends only translucent lines; opaque ones overwrite
    const bool saveBlend = g_comp.blend;
    const BlendFactor saveSrc = g_comp.blendSrc, saveDst = g_comp.blendDst;
    g_comp.blend = color[3] < 1.f;
    g_comp.blendSrc = BlendFactor_SrcAlpha;
    g_comp.blendDst = BlendFactor_OneMinusSrcAlpha;

    const float x0 = float(cmd.x0) + 0.5f, y0 = float(cmd.y0) + 0.5f;
    const float x1 = float(cmd.x1) + 0.5f, y1 = float(cmd.y1) + 0.5f;
    float dx = x1 - x0, dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len > 0.f)
    {
        // one pixel wide quad along the line
        const float nx = -dy / len * 0.5f;
        const float ny = dx / len * 0.5f;
        const StripVertex strip[4] = {
            { x0 + nx, y0 + ny, 0.f, 0.f },
            { x1 + nx, y1 + ny, 1.f, 0.f },
            { x0 - nx, y0 - ny, 0.f, 1.f },
            { x1 - nx, y1 - ny, 1.f, 1.f },
        };
        Comp_DrawStrip(g_comp.white, strip, 4, color, false);
    }

    g_comp.blend = saveBlend;
    g_comp.blendSrc = saveSrc;
    g_comp.blendDst = saveDst;
    return true;
}

bool RenderDraw_PushDebugMarker(const PushDebugMarkerCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_PopDebugMarker(const PopDebugMarkerCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_FlushState(const FlushStateCmd &, RenderState *state)
{
    if (state)
    {
        state->color = g_ColorWhite;
    }
    Comp_ClearTarget(g_comp.clearColor);
    Comp_ResetFrameState();
    return true;
}

bool RenderDraw_SetViewParams(const SetViewParamsCmd &cmd, RenderState *)
{
    const float left = float(cmd.scene_x);
    const float right = float(cmd.scene_x + cmd.scene_width);
    const float top = float(cmd.scene_y);
    const float bottom = float(cmd.scene_y + cmd.scene_height);
    CompView &v = g_comp.view;
    v.vpX = cmd.scene_x;
    v.vpW = cmd.scene_width;
    v.vpH = cmd.scene_height;
    if (cmd.proj_flipped_y)
    {
        // framebuffer pass: GL rows count from the bottom, which is where
        // the bitmap rows of the texture sampled later start - so the
        // viewport row is the GL one and the mapping is straight
        v.vpY = cmd.window_height - cmd.scene_y - cmd.scene_height;
        v.left = left;
        v.top = top;
        v.scaleX = (right > left) ? float(v.vpW) / (right - left) : 1.f;
        v.scaleY = (bottom > top) ? float(v.vpH) / (bottom - top) : 1.f;
    }
    else
    {
        // window pass: the ViewPortScaled zoom of the GL1 glOrtho call
        const float s = cmd.scene_scale;
        const float newRight = right * s;
        const float newBottom = bottom * s;
        const float l = (left * s) - (newRight - right);
        const float t = (top * s) - (newBottom - bottom);
        v.vpY = cmd.scene_y;
        v.left = l;
        v.top = t;
        v.scaleX = (newRight > l) ? float(v.vpW) / (newRight - l) : 1.f;
        v.scaleY = (newBottom > t) ? float(v.vpH) / (newBottom - t) : 1.f;
    }
    g_comp.tx = 0.f;
    g_comp.ty = 0.f;
    g_comp.txI = 0;
    g_comp.tyI = 0;
    g_comp.fastTx = true;
    g_comp.fastView = v.scaleX == 1.f && v.scaleY == 1.f && v.left == floorf(v.left) &&
                      v.top == floorf(v.top);
    g_comp.fastOffX = v.vpX - int(v.left);
    g_comp.fastOffY = v.vpY - int(v.top);
    return true;
}

bool HACKRender_SetViewParams(const SetViewParamsCmd &cmd)
{
    CompView &v = g_comp.view;
    v.vpX = cmd.scene_x;
    v.vpY = cmd.scene_y;
    v.vpW = cmd.window_width;
    v.vpH = cmd.window_height;
    v.left = 0.f;
    v.top = 0.f;
    v.scaleX = 1.f;
    v.scaleY = 1.f;
    g_comp.tx = 0.f;
    g_comp.ty = 0.f;
    g_comp.txI = 0;
    g_comp.tyI = 0;
    g_comp.fastTx = true;
    g_comp.fastView = v.scaleX == 1.f && v.scaleY == 1.f && v.left == floorf(v.left) &&
                      v.top == floorf(v.top);
    g_comp.fastOffX = v.vpX - int(v.left);
    g_comp.fastOffY = v.vpY - int(v.top);
    COMP_TRACE("view scene %d,%d %dx%d window %dx%d scale %.2f flip %d -> vp %d,%d %dx%d",
               cmd.scene_x, cmd.scene_y, cmd.scene_width, cmd.scene_height, cmd.window_width,
               cmd.window_height, cmd.scene_scale, int(cmd.proj_flipped_y), v.vpX, v.vpY, v.vpW,
               v.vpH);
    return true;
}

bool RenderDraw_SetModelViewTranslation(const SetModelViewTranslationCmd &cmd, RenderState *)
{
    g_comp.tx += cmd.pos[0];
    g_comp.ty += cmd.pos[1];
    g_comp.txI = int(g_comp.tx);
    g_comp.tyI = int(g_comp.ty);
    g_comp.fastTx = float(g_comp.txI) == g_comp.tx && float(g_comp.tyI) == g_comp.ty;
    return true;
}

bool RenderDraw_SetScissor(const SetScissorCmd &cmd, RenderState *)
{
    // GL1 converts the box against the viewport orientation; in target rows
    // both orientations come out as viewport top row + y
    g_comp.scissor = true;
    g_comp.scissorRect = amicomp_rect{ cmd.x, g_comp.view.vpY + cmd.y, int32_t(cmd.width),
                                       int32_t(cmd.height) };
    return true;
}

bool RenderDraw_DisableScissor(const DisableScissorCmd &, RenderState *)
{
    g_comp.scissor = false;
    return true;
}

bool RenderDraw_AlphaTest(const AlphaTestCmd &, RenderState *)
{
    g_comp.alphaTest = true;
    return true;
}

bool RenderDraw_DisableAlphaTest(const DisableAlphaTestCmd &, RenderState *)
{
    g_comp.alphaTest = false;
    return true;
}

bool RenderDraw_BlendState(const BlendStateCmd &cmd, RenderState *)
{
    g_comp.blend = true;
    g_comp.blendSrc = cmd.src;
    g_comp.blendDst = cmd.dst;
    g_comp.blendEq = cmd.equation;
    return true;
}

bool RenderDraw_DisableBlendState(const DisableBlendStateCmd &, RenderState *)
{
    g_comp.blend = false;
    return true;
}

bool RenderDraw_StencilState(const StencilStateCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_DisableStencilState(const DisableStencilStateCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_EnableStencilState(const EnableStencilStateCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_DepthState(const DepthStateCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_DisableDepthState(const DisableDepthStateCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_EnableDepthState(const EnableDepthStateCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_SetDrawMode(const SetDrawModeCmd &cmd, RenderState *)
{
    g_comp.drawMode = cmd.drawMode;
    return true;
}

bool RenderDraw_SetColorMask(const SetColorMaskCmd &cmd, RenderState *)
{
    g_comp.colorMask = cmd.mask;
    return true;
}

bool RenderDraw_SetColor(const SetColorCmd &cmd, RenderState *state)
{
    if (state)
    {
        state->color = cmd.color;
    }
    return true;
}

bool RenderDraw_SetClearColor(const SetClearColorCmd &cmd, RenderState *)
{
    for (int i = 0; i < 4; i++)
    {
        g_comp.clearColor[i] = cmd.color[i];
    }
    return true;
}

bool RenderDraw_SetColorPalette(const SetColorPaletteCmd &cmd, RenderState *)
{
    memcpy(g_comp.palette, cmd.palette, sizeof(g_comp.palette));
    return true;
}

bool RenderDraw_ClearRT(const ClearRTCmd &cmd, RenderState *)
{
    if (cmd.clearMask & ClearRT::ClearRT_Color)
    {
        Comp_ClearTarget(g_comp.clearColor);
    }
    return true;
}

bool RenderDraw_ShaderUniform(const ShaderUniformCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_ShaderLargeUniform(const ShaderLargeUniformCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_ShaderPipeline(const ShaderPipelineCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_DisableShaderPipeline(const DisableShaderPipelineCmd &, RenderState *)
{
    return true;
}

bool RenderDraw_GetFrameBufferPixels(const GetFrameBufferPixelsCmd &cmd, RenderState *)
{
    // glReadPixels: RGBA bytes, rows from the bottom of the target
    const size_t needed = size_t(cmd.width) * cmd.height * 4;
    if (!g_comp.target || !cmd.data || cmd.dataSize < needed || cmd.width == 0 || cmd.height == 0)
    {
        return true;
    }
    const int targetH = int(amicomp_bitmap_height(g_comp.target));
    const int topRow = targetH - cmd.y - int(cmd.height);
    std::vector<uint32_t> argb(size_t(cmd.width) * cmd.height);
    if (!amicomp_bitmap_read(g_comp.target, cmd.x, topRow, cmd.width, cmd.height, argb.data()))
    {
        return true;
    }
    uint8_t *out = static_cast<uint8_t *>(cmd.data);
    for (uint32_t row = 0; row < cmd.height; row++)
    {
        const uint32_t *src = &argb[size_t(cmd.height - 1 - row) * cmd.width];
        uint8_t *dst = out + size_t(row) * cmd.width * 4;
        for (uint32_t x = 0; x < cmd.width; x++)
        {
            const uint32_t p = src[x];
            dst[x * 4 + 0] = uint8_t(p >> 16);
            dst[x * 4 + 1] = uint8_t(p >> 8);
            dst[x * 4 + 2] = uint8_t(p);
            dst[x * 4 + 3] = uint8_t(p >> 24);
        }
    }
    return true;
}

texture_handle_t Render_CreateTexture2D(
    uint32_t width,
    uint32_t height,
    TextureGPUFormat,
    void *pixels,
    TextureFormat pixelsFormat)
{
    if (width == 0 || height == 0)
    {
        return RENDER_TEXTUREHANDLE_INVALID;
    }
    const uint64_t texT0 = SDL_GetPerformanceCounter();
    struct TexTimer
    {
        uint64_t t0;
        ~TexTimer()
        {
            g_FrameProfileUs[4] +=
                (SDL_GetPerformanceCounter() - t0) * 1000000u / SDL_GetPerformanceFrequency();
        }
    } texTimer{ texT0 };
    g_comp.texCreated++;
    static const bool eager = getenv("XUO_COMP_EAGER_TEXTURES") != nullptr;
    if (pixels && !eager)
    {
        // CPU copy only; the VRAM bitmap waits for a GPU draw (Comp_TexBitmap)
        const size_t count = size_t(width) * height;
        const texture_handle_t h = Comp_AddTexture(nullptr, width, height, true);
        CompTexture &t = g_comp.textures[h - 1];
        t.lazy = true;
        if (pixelsFormat == TextureFormat_Unsigned_A1_BGR5)
        {
            const uint16_t *src = static_cast<const uint16_t *>(pixels);
            t.cpu16.assign(src, src + count);
            g_comp.cpuTextureBytes += count * 2u;
        }
        else
        {
            t.cpu.resize(count);
            const uint32_t *src = static_cast<const uint32_t *>(pixels);
            for (size_t i = 0; i < count; i++)
            {
                const uint32_t p = src[i];
                t.cpu[i] = ((p & 0xFF) << 24) | (((p >> 8) & 0xFF) << 16) |
                           (((p >> 16) & 0xFF) << 8) | ((p >> 24) & 0xFF);
            }
            g_comp.cpuTextureBytes += count * 4u;
        }
        return h;
    }
    amicomp_bitmap *bm = amicomp_bitmap_create(width, height);
    if (!bm)
    {
        Error(Renderer, "compositing: no bitmap for a %ux%u texture", width, height);
        return RENDER_TEXTUREHANDLE_INVALID;
    }
    if (pixels)
    {
        const size_t count = size_t(width) * height;
        std::vector<uint32_t> argb(count);
        if (pixelsFormat == TextureFormat_Unsigned_A1_BGR5)
        {
            // GL_BGRA + GL_UNSIGNED_SHORT_1_5_5_5_REV: A bit 15, R 14-10,
            // G 9-5, B 4-0 in a host-order 16-bit word
            const uint16_t *src = static_cast<const uint16_t *>(pixels);
            for (size_t i = 0; i < count; i++)
            {
                const uint32_t c = src[i];
                const uint32_t r = (c >> 10) & 0x1F, g = (c >> 5) & 0x1F, b = c & 0x1F;
                argb[i] = ((c & 0x8000) ? 0xFF000000u : 0u) |
                          (((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8) |
                          ((b << 3) | (b >> 2));
            }
        }
        else
        {
            // GL_BGRA + GL_UNSIGNED_INT_8_8_8_8: B 31-24, G 23-16, R 15-8,
            // A 7-0 in a host-order 32-bit word
            const uint32_t *src = static_cast<const uint32_t *>(pixels);
            for (size_t i = 0; i < count; i++)
            {
                const uint32_t p = src[i];
                argb[i] = ((p & 0xFF) << 24) | (((p >> 8) & 0xFF) << 16) |
                          (((p >> 16) & 0xFF) << 8) | ((p >> 24) & 0xFF);
            }
        }
        amicomp_bitmap_upload(bm, argb.data(), width);
        const texture_handle_t h = Comp_AddTexture(bm, width, height, true);
        if (pixelsFormat == TextureFormat_Unsigned_A1_BGR5)
        {
            const uint16_t *src = static_cast<const uint16_t *>(pixels);
            g_comp.textures[h - 1].cpu16.assign(src, src + count);
            g_comp.cpuTextureBytes += count * 2u;
        }
        else
        {
            g_comp.textures[h - 1].cpu = std::move(argb);
            g_comp.cpuTextureBytes += count * 4u;
        }
        return h;
    }
    return Comp_AddTexture(bm, width, height, true);
}

bool Render_DestroyTexture(texture_handle_t texture)
{
    CompTexture *tex = Comp_Texture(texture);
    if (!tex)
    {
        return false;
    }
    if (tex->ownsBitmap && tex->bitmap != nullptr)
    {
        amicomp_bitmap_destroy(tex->bitmap);
    }
    g_comp.cpuTextureBytes -= tex->cpu16.size() * 2u + tex->cpu.size() * 4u;
    *tex = CompTexture{};
    return true;
}

frame_buffer_t Render_CreateFrameBuffer(uint32_t width, uint32_t height)
{
    amicomp_bitmap *bm = amicomp_bitmap_create(width, height);
    if (!bm)
    {
        Error(Renderer, "compositing: no bitmap for a %ux%u framebuffer", width, height);
        return frame_buffer_t{};
    }
    CompFrameBuffer fb;
    fb.bitmap = bm;
    fb.texture = Comp_AddTexture(bm, width, height, false);
    fb.used = true;
    size_t slot = g_comp.buffers.size();
    for (size_t i = 0; i < g_comp.buffers.size(); i++)
    {
        if (!g_comp.buffers[i].used)
        {
            slot = i;
            break;
        }
    }
    if (slot == g_comp.buffers.size())
    {
        g_comp.buffers.push_back(fb);
    }
    else
    {
        g_comp.buffers[slot] = fb;
    }
    return frame_buffer_t{ fb.texture, framebuffer_handle_t(slot + 1) };
}

bool Render_DestroyFrameBuffer(frame_buffer_t fb)
{
    const framebuffer_handle_t h = fb.handle;
    if (h == RENDER_FRAMEBUFFER_INVALID || h == 0 || h > g_comp.buffers.size() ||
        !g_comp.buffers[h - 1].used)
    {
        return false;
    }
    CompFrameBuffer &entry = g_comp.buffers[h - 1];
    if (g_comp.target == entry.bitmap)
    {
        g_comp.target = g_comp.backbuffer;
        g_comp.targetIsWindow = true;
    }
    Render_DestroyTexture(entry.texture);
    amicomp_bitmap_destroy(entry.bitmap);
    entry = CompFrameBuffer{};
    return true;
}

bool Render_CreateShaderPipeline(const char *, const char *, ShaderPipeline *)
{
    return false;
}

bool Render_DestroyShaderPipeline(ShaderPipeline *)
{
    return true;
}

uint32_t Render_GetUniformId(ShaderPipeline *, const char *)
{
    return 0;
}

bool Render_Init(SDL_Window *window)
{
    g_comp.window = window;
    void *win =
        SDL_GetPointerProperty(SDL_GetWindowProperties(window), "SDL.window.amigaos4.window", nullptr);
    if (!amicomp_init(win))
    {
        Error(Renderer, "compositing: graphics.library/layers.library unavailable");
        return false;
    }
    Info(Renderer, "compositing: graphics.library CompositeTags self-test: rect %s, triangles %s, tint %s",
         amicomp_rect_supported() ? "ok" : "FAILED",
         amicomp_vertex_supported() ? "ok" : "FAILED (no land hills/rotation/mirroring)",
         amicomp_tint_supported() ? "ok" : "FAILED (alpha only)");
    Comp_EnsureBackbuffer();
    if (!g_comp.backbuffer)
    {
        Error(Renderer, "compositing: unable to allocate the window backbuffer");
        amicomp_shutdown();
        return false;
    }
    g_comp.target = g_comp.backbuffer;
    g_comp.targetIsWindow = true;
    const int w = int(g_comp.backW), h = int(g_comp.backH);
    HACKRender_SetViewParams(SetViewParamsCmd{ 0, 0, w, h, w, h, -150, 150 });
    Comp_ClearTarget(g_comp.clearColor);
    // GL1 leaves standard alpha blending on after init: the splash is drawn
    // before the first BeginDraw resets the frame state
    g_comp.blend = true;
    g_comp.blendSrc = BlendFactor_SrcAlpha;
    g_comp.blendDst = BlendFactor_OneMinusSrcAlpha;
    g_comp.ready = true;
    Info(Renderer, "Graphics Successfully Initialized");
    return true;
}

void Render_Shutdown()
{
    if (!g_comp.ready)
    {
        return;
    }
    for (CompFrameBuffer &fb : g_comp.buffers)
    {
        if (fb.used)
        {
            amicomp_bitmap_destroy(fb.bitmap);
        }
    }
    for (CompTexture &t : g_comp.textures)
    {
        if (t.used && t.ownsBitmap && t.bitmap != nullptr)
        {
            amicomp_bitmap_destroy(t.bitmap);
        }
    }
    g_comp.buffers.clear();
    g_comp.textures.clear();
    g_comp.cpuTextureBytes = 0;
    amicomp_bitmap_destroy(g_comp.backbuffer);
    amicomp_bitmap_destroy(g_comp.white);
    amicomp_bitmap_destroy(g_comp.discSolid);
    amicomp_bitmap_destroy(g_comp.discGradient);
    g_comp.backbuffer = g_comp.white = g_comp.discSolid = g_comp.discGradient = nullptr;
    g_comp.target = nullptr;
    amicomp_shutdown();
    g_comp.ready = false;
}

void Render_GL1Uninstall()
{
}

void Render_GL1BeginDraw()
{
    Comp_EnsureBackbuffer();
    // every frame starts on the window: an offscreen buffer left bound by
    // the previous frame (a Use() without its Release()) would otherwise
    // swallow the next frame's world pass
    if (!g_comp.targetIsWindow)
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            Warning(Renderer, "compositing: frame began on offscreen target %s, reset to window",
                    Comp_TargetName());
        }
    }
    g_comp.target = g_comp.backbuffer;
    g_comp.targetIsWindow = true;
    Comp_ClearTarget(g_comp.clearColor);
    Comp_ResetFrameState();
}

void Render_GL1EndDraw()
{
    g_comp.alphaTest = false;
    Comp_Present();
}

void Render_SwapBuffers()
{
    g_comp.alphaTest = false;
    Comp_Present();
}

RenderState Render_DefaultState()
{
    RenderState state = {};
    state.color = g_ColorWhite;
    state.clearColor = g_ColorBlack;
    state.colorMask = ColorMask::ColorMask_All;
    return state;
}

bool Render_ResetState()
{
    g_comp.blend = true;
    g_comp.blendSrc = BlendFactor_SrcAlpha;
    g_comp.blendDst = BlendFactor_OneMinusSrcAlpha;
    g_comp.alphaTest = false;
    g_comp.scissor = false;
    return true;
}

bool HACKRender_GetFrameBuffer(RenderCmdList *, frame_buffer_t *)
{
    return true;
}

void Render_ResetCmdList(RenderCmdList *, RenderState)
{
}

bool Render_AppendCmd(RenderCmdList *, const void *, uint32_t)
{
    return true;
}

bool Render_AppendCmdType(RenderCmdList *, RenderCommandType, const void *, uint32_t)
{
    return true;
}

// frame phases (CrossUO.cpp): select, prepare, gump listing, render (which
// includes texture uploads and present), texture uploads, present
uint64_t g_FrameProfileUs[20];

CompLoadTimer::CompLoadTimer(int s)
    : slot(s)
    , t0(SDL_GetPerformanceCounter())
{
}

CompLoadTimer::~CompLoadTimer()
{
    g_FrameProfileUs[slot] +=
        (SDL_GetPerformanceCounter() - t0) * 1000000u / SDL_GetPerformanceFrequency();
}

// CPU world raster around CGameScreen::DrawGameWindow: the world pass is
// blended on the CPU into a RAM buffer covering the current viewport, then
// uploaded once and copied into the window bitmap. Only for a 1:1 view.
void Render_CompWorldBegin()
{
    auto &w = g_comp.world;
    w.active = false;
    static const bool off = getenv("XUO_COMP_GPU_WORLD") != nullptr;
    if (off || !g_comp.fastView || !g_comp.fastTx || g_comp.target != g_comp.backbuffer ||
        g_comp.view.vpW <= 0 || g_comp.view.vpH <= 0)
    {
        return;
    }
    const amicomp_rect r = { g_comp.view.vpX, g_comp.view.vpY, g_comp.view.vpW, g_comp.view.vpH };
    static const bool force32 = getenv("XUO_COMP_WORLD32") != nullptr;
    if (force32)
    {
        w.use15 = false;
    }
    static bool bitmapIs15 = false;
    if (w.bitmap == nullptr || int(amicomp_bitmap_width(w.bitmap)) != r.w ||
        int(amicomp_bitmap_height(w.bitmap)) != r.h || bitmapIs15 != w.use15)
    {
        amicomp_bitmap_destroy(w.bitmap);
        w.bitmap = nullptr;
        // the VRAM bitmap stays 32-bit (the A1222 driver will not composite a
        // 15-bit source onto the window); WritePixelArray converts the 15-bit
        // CPU buffer during the upload
        w.bitmap = amicomp_bitmap_create(uint32_t(r.w), uint32_t(r.h));
        bitmapIs15 = w.use15;
        w.prevValid = false;
        if (w.bitmap == nullptr)
        {
            return;
        }
    }
    w.rect = r;
    // sized now, cleared by Render_CompWorldRestoreLand (or at the end when
    // nothing drew the land): a restored land layer overwrites every pixel
    if (w.use15)
    {
        w.buf16.resize(size_t(r.w) * size_t(r.h));
    }
    else
    {
        w.buf.resize(size_t(r.w) * size_t(r.h));
    }
    if (r.x != w.prevRect.x || r.y != w.prevRect.y || r.w != w.prevRect.w || r.h != w.prevRect.h)
    {
        w.prevValid = false;
    }
    w.needClear = true;
    if (w.landSwapped)
    {
        w.buf16.swap(w.land16);
        w.buf.swap(w.land32);
        w.landSwapped = false;
        w.landSaved = false;
        w.prevValid = false;
    }
    w.record = false;
    w.restorePending = false;
    w.fullDamage = true;
    w.scrolling = false;
    w.landStrips = 0;
    w.draws.clear();
    w.active = true;
}

namespace
{
void Comp_WorldClear()
{
    auto &w = g_comp.world;
    if (!w.needClear)
    {
        return;
    }
    w.needClear = false;
    CompScopeTimer clearTimer{ 3 };
    if (w.use15)
    {
        std::fill(w.buf16.begin(), w.buf16.end(), uint16_t(0));
    }
    else
    {
        std::fill(w.buf.begin(), w.buf.end(), 0xFF000000u);
    }
}
}

bool Render_CompWorldRestoreLand(bool valid)
{
    auto &w = g_comp.world;
    if (!w.active)
    {
        return false;
    }
    const bool same = valid && w.landSaved && w.landUse15 == w.use15 &&
                      w.landRect.x == w.rect.x && w.landRect.y == w.rect.y &&
                      w.landRect.w == w.rect.w && w.landRect.h == w.rect.h;
    if (!same)
    {
        w.landMisses++;
        Comp_WorldClear();
        return false;
    }
    w.landHits++;
    w.needClear = false;
    static const bool noDamage = getenv("XUO_COMP_NO_DAMAGE") != nullptr;
    if (!noDamage)
    {
        w.record = true;
        if (w.prevValid)
        {
            // the buffer still holds the last frame: Render_CompWorldEnd
            // restores the land only under what changed
            w.restorePending = true;
            w.fullDamage = false;
            return true;
        }
    }
    CompScopeTimer clearTimer{ 3 };
    if (w.use15)
    {
        memcpy(w.buf16.data(), w.land16.data(), w.buf16.size() * sizeof(uint16_t));
    }
    else
    {
        memcpy(w.buf.data(), w.land32.data(), w.buf.size() * sizeof(uint32_t));
    }
    return true;
}

// The view moved by (dx,dy) pixels with nothing else changed: shift the saved
// land layer, blank the edges it exposed and put it in the buffer. The caller
// then redraws the land pass (clipped to those edges) and saves it again.
namespace
{
// Shifts a W x H layer in place so new(x,y) = old(x - dx, y - dy); the
// exposed edges get blank
void Comp_ShiftLayer(uint8_t *base, int W, int H, size_t px, int dx, int dy, uint32_t blank)
{
    const size_t pitch = size_t(W) * px;
    const int n = W - std::abs(dx);
    const int sx = std::max(0, -dx), tx = std::max(0, dx);
    auto fill = [&](uint8_t *p, int count) {
        if (px == 2u || blank == 0u)
        {
            memset(p, 0, size_t(count) * px);
            return;
        }
        uint32_t *q = reinterpret_cast<uint32_t *>(p);
        for (int i = 0; i < count; i++)
        {
            q[i] = blank;
        }
    };
    // rows in the order that never reads an already overwritten row
    for (int k = 0; k < H; k++)
    {
        const int y = dy > 0 ? H - 1 - k : k;
        uint8_t *drow = base + size_t(y) * pitch;
        const int oy = y - dy;
        if (oy < 0 || oy >= H)
        {
            fill(drow, W);
            continue;
        }
        memmove(drow + size_t(tx) * px, base + size_t(oy) * pitch + size_t(sx) * px, size_t(n) * px);
        if (dx > 0)
        {
            fill(drow, dx);
        }
        else if (dx < 0)
        {
            fill(drow + size_t(n) * px, -dx);
        }
    }
}
}

// The view moved by (dx,dy) pixels with nothing else changed. With damage
// tracking: shift last frame and the land layer in place, draw the land pass
// (clipped to the exposed edges) into the land layer, and let
// Render_CompWorldEnd redraw only what changed at its shifted place. Without:
// put the shifted land in the buffer for a full object pass.
bool Render_CompWorldScrollLand(int dx, int dy)
{
    auto &w = g_comp.world;
    static const bool off = getenv("XUO_COMP_NO_LAND_SCROLL") != nullptr;
    static const bool noDamage = getenv("XUO_COMP_NO_DAMAGE") != nullptr;
    static const bool noFrameScroll = getenv("XUO_COMP_NO_FRAME_SCROLL") != nullptr;
    if (off || !w.active || !w.landSaved || w.landUse15 != w.use15 || w.landRect.x != w.rect.x ||
        w.landRect.y != w.rect.y || w.landRect.w != w.rect.w || w.landRect.h != w.rect.h ||
        std::abs(dx) >= w.rect.w / 2 || std::abs(dy) >= w.rect.h / 2)
    {
        return false;
    }
    CompScopeTimer clearTimer{ 3 };
    w.needClear = false;
    w.landScrolls++;
    const int W = w.rect.w, H = w.rect.h;
    const size_t px = w.use15 ? sizeof(uint16_t) : sizeof(uint32_t);
    const uint32_t blank = w.use15 ? 0u : 0xFF000000u;
    auto bytes = [&](bool land) {
        return w.use15 ? reinterpret_cast<uint8_t *>(land ? w.land16.data() : w.buf16.data())
                       : reinterpret_cast<uint8_t *>(land ? w.land32.data() : w.buf.data());
    };
    Comp_ShiftLayer(bytes(true), W, H, px, dx, dy, blank);
    if (!noDamage && !noFrameScroll && w.prevValid)
    {
        Comp_ShiftLayer(bytes(false), W, H, px, dx, dy, blank);
        w.buf16.swap(w.land16);
        w.buf.swap(w.land32);
        w.landSwapped = true;
        w.scrolling = true;
        w.scrollX = dx;
        w.scrollY = dy;
    }
    else
    {
        memcpy(bytes(false), bytes(true), size_t(W) * size_t(H) * px);
    }
    w.landStrips = 0;
    if (dx != 0)
    {
        w.landStrip[w.landStrips++] = { w.rect.x + (dx > 0 ? 0 : W + dx), w.rect.y, std::abs(dx), H };
    }
    if (dy != 0)
    {
        w.landStrip[w.landStrips++] = { w.rect.x, w.rect.y + (dy > 0 ? 0 : H + dy), W, std::abs(dy) };
    }
    if (w.landStrips == 0)
    {
        w.landStrip[w.landStrips++] = { w.rect.x, w.rect.y, 0, 0 }; // nothing exposed
    }
    return true;
}

void Render_CompWorldSaveLand()
{
    auto &w = g_comp.world;
    if (w.landSwapped)
    {
        // the land pass drew into the (shifted) land layer: it is saved as it
        // is, and the buffer holds last frame, shifted
        w.buf16.swap(w.land16);
        w.buf.swap(w.land32);
        w.landSwapped = false;
        w.record = true; // landStrips stay for Render_CompWorldEnd (exposed edges are damage)
        w.fullDamage = false;
        w.restorePending = true;
        return;
    }
    w.landStrips = 0;
    w.landSaved = false;
    if (!w.active)
    {
        return;
    }
    Comp_WorldClear(); // no land drawn at all: save the cleared layer
    CompScopeTimer clearTimer{ 3 };
    if (w.use15)
    {
        w.land16 = w.buf16;
        w.land32.clear();
    }
    else
    {
        w.land32 = w.buf;
        w.land16.clear();
    }
    w.landRect = w.rect;
    w.landUse15 = w.use15;
    w.landSaved = true;
    static const bool noDamage = getenv("XUO_COMP_NO_DAMAGE") != nullptr;
    w.record = !noDamage; // the objects over the new land: recorded, drawn in full at the end
    w.fullDamage = true;
}

void Render_CompSetHue(uint16_t hue)
{
    g_comp.hue = hue;
    if (hue == 0u || !amicomp_tint_supported())
    {
        return;
    }
    // tinting hardware: the GPU path approximates the hue by its top entries
    // (Comp_Color reads palette[90..95])
    bool partial = false;
    const uint16_t *lut = Comp_HueFor(SDM_COLORED, &partial);
    for (int e = 30; e < 32; e++)
    {
        const uint32_t c = lut[e];
        g_comp.palette[e * 3 + 0] = float((c >> 10) & 31u) / 31.f;
        g_comp.palette[e * 3 + 1] = float((c >> 5) & 31u) / 31.f;
        g_comp.palette[e * 3 + 2] = float(c & 31u) / 31.f;
    }
}

void Render_CompSetColorBytes(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    // byte -> IEEE float bits, built once; the stores below are integer
    static uint32_t s_bits[256];
    static bool s_ready = false;
    if (!s_ready)
    {
        for (int i = 0; i < 256; i++)
        {
            const float f = float(i) / 255.f;
            memcpy(&s_bits[i], &f, sizeof(f));
        }
        s_bits[255] = kFloatOne;
        s_ready = true;
    }
    if (g_renderCmdList == nullptr)
    {
        return;
    }
    float4 &c = g_renderCmdList->state.color;
    memcpy(&c.rgba[0], &s_bits[r], sizeof(uint32_t));
    memcpy(&c.rgba[1], &s_bits[g], sizeof(uint32_t));
    memcpy(&c.rgba[2], &s_bits[b], sizeof(uint32_t));
    memcpy(&c.rgba[3], &s_bits[a], sizeof(uint32_t));
}

bool Render_CompDrawLandTile(texture_handle_t tex, int x, int y, int rx, int ry, int rw, int rh,
                             int drawMode, const uint16_t light[4])
{
    CompScopeTimer quadTimer{ 6 };
    CompTexture *t = Comp_Texture(tex);
    if (t == nullptr || !Comp_WorldLandTile(t, x, y, rx, ry, rw, rh, drawMode, light))
    {
        return false;
    }
    g_comp.drawMode = SDM_NO_COLOR;
    return true;
}

void Render_CompDrawSprite(
    texture_handle_t tex, int x, int y, uint32_t w, uint32_t h, bool mirror, int alpha)
{
    CompScopeTimer quadTimer{ 6 };
    CompTexture *t = Comp_Texture(tex);
    RenderState *state = g_renderCmdList != nullptr ? &g_renderCmdList->state : nullptr;
    if (t != nullptr && w == t->width && h == t->height)
    {
        static const float4 s_none = g_ColorInvalid;
        const float4 &c = (alpha >= 0 || state == nullptr) ? s_none : state->color;
        if (Comp_SpriteCore(t, x, y, mirror, c, alpha > 255 ? 255 : alpha))
        {
            return;
        }
    }
    // anything else: the float command path
    DrawQuadCmd cmd{ tex, x, y, w, h };
    cmd.mirrored = mirror;
    if (alpha >= 0)
    {
        cmd.color = float4{ 1.f, 1.f, 1.f, float(alpha > 255 ? 255 : alpha) / 255.f };
    }
    RenderDraw_DrawQuad(cmd, state);
}

namespace
{
bool Comp_RectsTouch(const amicomp_rect &a, const amicomp_rect &b, int gap)
{
    return a.x <= b.x + b.w + gap && b.x <= a.x + a.w + gap && a.y <= b.y + b.h + gap &&
           b.y <= a.y + a.h + gap;
}

amicomp_rect Comp_RectUnion(const amicomp_rect &a, const amicomp_rect &b)
{
    const int x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    const int x1 = std::max(a.x + a.w, b.x + b.w), y1 = std::max(a.y + a.h, b.y + b.h);
    return { x0, y0, x1 - x0, y1 - y0 };
}

void Comp_AddDamage(std::vector<amicomp_rect> &rects, amicomp_rect r)
{
    if (r.w <= 0 || r.h <= 0)
    {
        return;
    }
    for (;;)
    {
        bool merged = false;
        for (size_t i = 0; i < rects.size(); i++)
        {
            // merge only when the union adds little: the exposed left and top
            // strips of a diagonal scroll touch at a corner, and their union
            // is the whole view
            const amicomp_rect u = Comp_RectUnion(rects[i], r);
            const uint64_t areaU = uint64_t(u.w) * uint64_t(u.h);
            const uint64_t areaAB = uint64_t(rects[i].w) * uint64_t(rects[i].h) + uint64_t(r.w) * uint64_t(r.h);
            if (Comp_RectsTouch(rects[i], r, 8) && areaU <= areaAB + areaAB / 2 + 4096u)
            {
                r = Comp_RectUnion(rects[i], r);
                rects.erase(rects.begin() + long(i));
                merged = true;
                break;
            }
        }
        if (!merged)
        {
            break;
        }
    }
    rects.push_back(r);
}

// Last frame's sprites where they are after the view scrolled by (sx,sy)
void Comp_WorldShiftPrev(int sx, int sy)
{
    auto &w = g_comp.world;
    for (auto &d : w.prevDraws)
    {
        d.dx += sx;
        d.dy += sy;
        int tw = d.r.w, th = d.r.h, ox = d.r.x + sx, oy = d.r.y + sy;
        if (d.handle != 0 && d.handle <= g_comp.textures.size())
        {
            const CompTexture &t = g_comp.textures[d.handle - 1];
            if (t.used && t.gen == d.gen)
            {
                tw = int(t.width);
                th = int(t.height);
                ox = d.dx;
                oy = d.dy;
            }
        }
        const int x0 = std::max({ ox, d.clip.x, w.rect.x });
        const int y0 = std::max({ oy, d.clip.y, w.rect.y });
        const int x1 = std::min({ ox + tw, d.clip.x + d.clip.w, w.rect.x + w.rect.w });
        const int y1 = std::min({ oy + th, d.clip.y + d.clip.h, w.rect.y + w.rect.h });
        d.r = (x0 < x1 && y0 < y1) ? amicomp_rect{ x0, y0, x1 - x0, y1 - y0 }
                                   : amicomp_rect{ 0, 0, 0, 0 };
        Comp_WorldDrawHash(d);
    }
}

// The pixels that differ between the previous frame's sprites and this
// frame's: the rectangles of every sprite present in only one of the lists.
void Comp_WorldDamage(std::vector<amicomp_rect> &rects)
{
    auto &w = g_comp.world;
    const auto &a = w.prevDraws;
    const auto &b = w.draws;
    if (a.size() == b.size())
    {
        size_t i = 0;
        while (i < a.size() && a[i].hash == b[i].hash)
        {
            i++;
        }
        if (i == a.size())
        {
            return; // the same frame
        }
    }
    std::vector<std::pair<uint32_t, uint32_t>> ha(a.size()), hb(b.size());
    for (size_t i = 0; i < a.size(); i++)
    {
        ha[i] = { a[i].hash, uint32_t(i) };
    }
    for (size_t i = 0; i < b.size(); i++)
    {
        hb[i] = { b[i].hash, uint32_t(i) };
    }
    std::sort(ha.begin(), ha.end());
    std::sort(hb.begin(), hb.end());
    size_t i = 0, j = 0;
    // XUO_COMP_STATS: once a second, how many sprites differ in a scrolled
    // frame and the first new one next to last frame's draw of the same texture
    static const bool stats = getenv("XUO_COMP_STATS") != nullptr;
    static uint32_t s_diagTick = 0;
    const bool diag = stats && w.scrolling && SDL_GetTicks() >= s_diagTick;
    uint32_t gone = 0, added = 0;
    using Draw = std::decay<decltype(w.draws)>::type::value_type;
    const Draw *sample = nullptr;
    while (i < ha.size() || j < hb.size())
    {
        if (j == hb.size() || (i < ha.size() && ha[i].first < hb[j].first))
        {
            gone++;
            Comp_AddDamage(rects, a[ha[i++].second].r);
        }
        else if (i == ha.size() || hb[j].first < ha[i].first)
        {
            added++;
            if (sample == nullptr)
            {
                sample = &b[hb[j].second];
            }
            Comp_AddDamage(rects, b[hb[j++].second].r);
        }
        else
        {
            i++;
            j++;
        }
    }
    // many scattered rectangles (mobiles, animations all over the view): cover
    // them with 64 px cells and hand back the cell runs, merged down the rows.
    // One bounding box here turned most walking frames into full redraws.
    if (rects.size() > 12)
    {
        constexpr int cell = 64;
        const int cw = (w.rect.w + cell - 1) / cell, ch = (w.rect.h + cell - 1) / cell;
        std::vector<uint8_t> grid(size_t(cw) * size_t(ch), 0);
        for (const amicomp_rect &r : rects)
        {
            const int cx0 = std::max(0, (r.x - w.rect.x) / cell);
            const int cy0 = std::max(0, (r.y - w.rect.y) / cell);
            const int cx1 = std::min(cw - 1, (r.x + r.w - 1 - w.rect.x) / cell);
            const int cy1 = std::min(ch - 1, (r.y + r.h - 1 - w.rect.y) / cell);
            for (int cy = cy0; cy <= cy1; cy++)
            {
                memset(&grid[size_t(cy) * size_t(cw) + size_t(cx0)], 1, size_t(cx1 - cx0 + 1));
            }
        }
        rects.clear();
        std::vector<amicomp_rect> open; // runs of the row above, still growing down
        for (int cy = 0; cy <= ch; cy++)
        {
            std::vector<amicomp_rect> runs;
            for (int cx = 0; cy < ch && cx < cw;)
            {
                if (grid[size_t(cy) * size_t(cw) + size_t(cx)] == 0)
                {
                    cx++;
                    continue;
                }
                const int start = cx;
                while (cx < cw && grid[size_t(cy) * size_t(cw) + size_t(cx)] != 0)
                {
                    cx++;
                }
                runs.push_back({ start, cy, cx - start, 1 });
            }
            std::vector<amicomp_rect> next;
            for (const amicomp_rect &o : open)
            {
                auto it = std::find_if(runs.begin(), runs.end(), [&](const amicomp_rect &n) {
                    return n.x == o.x && n.w == o.w;
                });
                if (it != runs.end())
                {
                    next.push_back({ o.x, o.y, o.w, o.h + 1 });
                    runs.erase(it);
                }
                else
                {
                    const int x0 = w.rect.x + o.x * cell, y0 = w.rect.y + o.y * cell;
                    const int x1 = std::min(w.rect.x + (o.x + o.w) * cell, w.rect.x + w.rect.w);
                    const int y1 = std::min(w.rect.y + (o.y + o.h) * cell, w.rect.y + w.rect.h);
                    rects.push_back({ x0, y0, x1 - x0, y1 - y0 });
                }
            }
            next.insert(next.end(), runs.begin(), runs.end());
            open.swap(next);
        }
    }
    uint64_t area = 0;
    for (const amicomp_rect &r : rects)
    {
        area += uint64_t(r.w) * uint64_t(r.h);
    }
    if (diag)
    {
        s_diagTick = SDL_GetTicks() + 1000;
        const Draw *old = nullptr;
        for (size_t k = 0; sample != nullptr && k < a.size(); k++)
        {
            if (a[k].handle == sample->handle &&
                (old == nullptr || std::abs(a[k].dx - sample->dx) + std::abs(a[k].dy - sample->dy) <
                                       std::abs(old->dx - sample->dx) + std::abs(old->dy - sample->dy)))
            {
                old = &a[k];
            }
        }
        Info(Renderer,
             "damage (scrolled %d,%d): %u of %u sprites gone, %u of %u new, %u rects, %u%% of the view",
             w.scrollX, w.scrollY, gone, unsigned(a.size()), added, unsigned(b.size()),
             unsigned(rects.size()), unsigned(area * 100u / (uint64_t(w.rect.w) * uint64_t(w.rect.h))));
        if (sample != nullptr)
        {
            Info(Renderer,
                 "damage sample: new at %d,%d r %d,%d %dx%d gen %u a %u hue %u op %u f %u; "
                 "last frame %s %d,%d r %d,%d %dx%d gen %u a %u hue %u op %u f %u",
                 sample->dx, sample->dy, sample->r.x, sample->r.y, sample->r.w, sample->r.h,
                 sample->gen, sample->alpha, sample->hue, sample->op, sample->flags,
                 old != nullptr ? "at" : "none", old ? old->dx : 0, old ? old->dy : 0,
                 old ? old->r.x : 0, old ? old->r.y : 0, old ? old->r.w : 0, old ? old->r.h : 0,
                 old ? old->gen : 0u, old ? old->alpha : 0u, old ? unsigned(old->hue) : 0u,
                 old ? unsigned(old->op) : 0u, old ? unsigned(old->flags) : 0u);
        }
    }
    if (area * 10u >= uint64_t(w.rect.w) * uint64_t(w.rect.h) * 7u)
    {
        rects.assign(1, w.rect);
    }
}

// Land back under rect r (the buffer held last frame there), then every
// recorded sprite that touches r, clipped to it
void Comp_WorldRedraw(const amicomp_rect &r, bool restoreLand)
{
    auto &w = g_comp.world;
    if (restoreLand)
    {
        CompScopeTimer clearTimer{ 3 };
        for (int y = r.y; y < r.y + r.h; y++)
        {
            const size_t o = size_t(y - w.rect.y) * size_t(w.rect.w) + size_t(r.x - w.rect.x);
            if (w.use15)
            {
                memcpy(w.buf16.data() + o, w.land16.data() + o, size_t(r.w) * sizeof(uint16_t));
            }
            else
            {
                memcpy(w.buf.data() + o, w.land32.data() + o, size_t(r.w) * sizeof(uint32_t));
            }
        }
    }
    CompScopeTimer blendTimer{ 1 };
    for (const auto &d : w.draws)
    {
        if (!Comp_RectsTouch(d.r, r, -1) || d.handle == 0 || d.handle > g_comp.textures.size())
        {
            continue;
        }
        const CompTexture &t = g_comp.textures[d.handle - 1];
        if (!t.used || t.gen != d.gen)
        {
            continue;
        }
        const int x0 = std::max(d.clip.x, r.x), y0 = std::max(d.clip.y, r.y);
        const int x1 = std::min(d.clip.x + d.clip.w, r.x + r.w);
        const int y1 = std::min(d.clip.y + d.clip.h, r.y + r.h);
        if (x0 >= x1 || y0 >= y1)
        {
            continue;
        }
        const amicomp_rect clip = { x0, y0, x1 - x0, y1 - y0 };
        Comp_WorldBlit(t, d.dx, d.dy, (d.flags & 1u) != 0u, d.alpha, static_cast<enum amicomp_op>(d.op), clip,
                       d.hue != 0u ? Comp_HueLut(d.hue) : nullptr, (d.flags & 2u) != 0u);
    }
}
}

void Render_CompWorldEnd()
{
    auto &w = g_comp.world;
    if (!w.active)
    {
        return;
    }
    Comp_WorldClear();
    w.active = false;
    std::vector<amicomp_rect> rects;
    if (w.record)
    {
        if (w.fullDamage || !w.prevValid)
        {
            rects.assign(1, w.rect);
            Comp_WorldRedraw(w.rect, false);
        }
        else
        {
            if (w.scrolling)
            {
                Comp_WorldShiftPrev(w.scrollX, w.scrollY);
                for (int i = 0; i < w.landStrips; i++)
                {
                    if (w.landStrip[i].w > 0 && w.landStrip[i].h > 0)
                    {
                        Comp_AddDamage(rects, w.landStrip[i]);
                    }
                }
            }
            Comp_WorldDamage(rects);
            for (const amicomp_rect &r : rects)
            {
                Comp_WorldRedraw(r, w.restorePending);
            }
        }
        w.prevDraws.swap(w.draws);
        w.draws.clear();
        w.prevValid = true;
        w.prevRect = w.rect;
    }
    else
    {
        rects.assign(1, w.rect);
        w.prevValid = false;
    }
    const bool scrolled = w.scrolling;
    w.record = false;
    w.restorePending = false;
    w.scrolling = false;
    const bool full = rects.size() == 1 && rects[0].w == w.rect.w && rects[0].h == w.rect.h;
    if (scrolled && !full)
    {
        // the VRAM copy follows the shift with one blit; only the damage is uploaded
        CompScopeTimer uploadTimer{ 2 };
        amicomp_bitmap_shift(w.bitmap, w.scrollX, w.scrollY);
    }
    if (rects.empty())
    {
        w.framesSkipped++;
    }
    else if (full)
    {
        w.framesFull++;
    }
    else
    {
        w.framesPartial++;
    }
    {
        CompScopeTimer uploadTimer{ 2 };
        // XUO_COMP_NO_STREAM: WritePixelArray instead of the RAM bitmap + BltBitMap
        static const bool noStream = getenv("XUO_COMP_NO_STREAM") != nullptr;
        if (full)
        {
            w.uploadPixels += uint64_t(w.rect.w) * uint64_t(w.rect.h);
            if (w.use15 && !noStream)
            {
                amicomp_bitmap_stream15(w.bitmap, w.buf16.data(), uint32_t(w.rect.w));
            }
            else if (w.use15)
            {
                amicomp_bitmap_upload15(w.bitmap, w.buf16.data(), uint32_t(w.rect.w));
            }
            else
            {
                amicomp_bitmap_upload(w.bitmap, w.buf.data(), uint32_t(w.rect.w));
            }
        }
        else
        {
            for (const amicomp_rect &r : rects)
            {
                w.uploadPixels += uint64_t(r.w) * uint64_t(r.h);
                const uint32_t ox = uint32_t(r.x - w.rect.x), oy = uint32_t(r.y - w.rect.y);
                if (w.use15)
                {
                    amicomp_bitmap_upload15_rect(w.bitmap, w.buf16.data(), uint32_t(w.rect.w), ox,
                                                 oy, uint32_t(r.w), uint32_t(r.h));
                }
                else
                {
                    amicomp_bitmap_upload_rect(w.bitmap, w.buf.data(), uint32_t(w.rect.w), ox, oy,
                                               uint32_t(r.w), uint32_t(r.h));
                }
            }
        }
    }
    const amicomp_rect clip = { w.rect.x, w.rect.y, w.rect.w, w.rect.h };
    const bool ok = amicomp_blit_1to1(w.bitmap, g_comp.backbuffer, 0, 0, w.rect.w, w.rect.h,
                                      w.rect.x, w.rect.y, &clip, 0xFFFFFFFFu, AMICOMP_COPY) != 0;
    if (!ok && w.use15)
    {
        // the driver will not composite the 15-bit bitmap: 32-bit from the next frame
        Warning(Renderer, "compositing: 15-bit world composite failed, switching to 32-bit");
        w.use15 = false;
        w.prevValid = false;
    }
    Comp_CheckResult(ok);
}

// texture cache size for the client's garbage collector (CGame::ClearUnusedTextures)
uint32_t Render_TextureMemoryKiB()
{
    return amicomp_live_kib() + uint32_t(g_comp.cpuTextureBytes >> 10);
}

#endif // USE_GL1 && XUO_RENDER_COMPOSITING
