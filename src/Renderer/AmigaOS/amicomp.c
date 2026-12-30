// SPDX-License-Identifier: AGPL-3.0-or-later
//
// amicomp: graphics.library CompositeTags() drawing for AmigaOS 4 (see
// amicomp.h). Patterns follow the SDK's Examples/CompositeYUV and the
// CompositeTagList AutoDoc (vertex array mode).

#include "amicomp.h"

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/layers.h>
#include <proto/intuition.h>
#include <proto/timer.h>
#include <devices/timer.h>
#include <graphics/composite.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <graphics/layers.h>
#include <intuition/intuition.h>
#include <utility/hooks.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>

struct amicomp_bitmap
{
    struct BitMap *bm;
    struct BitMap *ramBm; // lazy BMATags_UserPrivate staging bitmap for streaming
    uint32_t w, h;
};

static struct Library *s_GfxBase;
static struct Library *s_LayersBase;
static struct GraphicsIFace *s_IGfx;
static struct LayersIFace *s_ILayers;
static struct BitMap *s_friendBm;

// Native timer.device E-clock (~52 ns vs clib4 clock_gettime ~356 ns)
static struct MsgPort *s_TimerPort;
static struct TimeRequest *s_TimerReq;
static struct TimerIFace *s_ITimer;
static uint32_t s_EClockFreq;
static int s_statsEnabled;

// 4.1 KB L1-resident LUT for 15-bit (0RRRRRGGGGGBBBBB) -> 32-bit (0xFFRRGGBB):
// s_lutR5[32] (128 B) + s_lutGB10[1024] (4096 B). Exact perceptual 32-level
// UO colour expansion while occupying only 4.1 KB of the A1222's 32 KB L1 cache.
static uint32_t s_lutR5[32];
static uint32_t s_lutGB10[1024];
static int s_lut15Ready;

static void amicomp_init_lut15(void)
{
    if (s_lut15Ready)
        return;
    static const uint8_t exp5[32] = {
        0x00, 0x08, 0x10, 0x18, 0x20, 0x29, 0x31, 0x39,
        0x41, 0x4A, 0x52, 0x5A, 0x62, 0x6A, 0x73, 0x7B,
        0x83, 0x8B, 0x94, 0x9C, 0xA4, 0xAC, 0xB4, 0xBD,
        0xC5, 0xCD, 0xD5, 0xDE, 0xE6, 0xEE, 0xF6, 0xFF
    };
    for (uint32_t r = 0; r < 32; r++)
    {
        s_lutR5[r] = 0xFF000000u | ((uint32_t)exp5[r] << 16);
    }
    for (uint32_t gb = 0; gb < 1024; gb++)
    {
        const uint32_t g = (gb >> 5) & 0x1Fu;
        const uint32_t b = gb & 0x1Fu;
        s_lutGB10[gb] = ((uint32_t)exp5[g] << 8) | (uint32_t)exp5[b];
    }
    s_lut15Ready = 1;
}

static amicomp_bitmap *s_white; // 1x1 opaque white: source for tinted fills
static int s_rectOk;
static int s_vertexOk;
static int s_tintOk;

static uint32_t s_calls, s_failures, s_lastError;
static uint64_t s_compNs; // time inside CompositeTags since the last stats call
static uint32_t s_rejected;                 // triangle batches refused by the sanity check
static uint32_t s_liveBitmaps, s_peakBitmaps;
static uint64_t s_liveBytes, s_peakBytes;

static uint32_t amicomp_operator(enum amicomp_op op)
{
    switch (op)
    {
        case AMICOMP_COPY:
            return COMPOSITE_Src;
        case AMICOMP_ADD:
            return COMPOSITE_Plus;
        case AMICOMP_OVER:
        default:
            return COMPOSITE_Src_Over_Dest;
    }
}

static uint64_t amicomp_ns(void)
{
    if (!s_statsEnabled || !s_ITimer || s_EClockFreq == 0)
        return 0;
    struct EClockVal ec;
    s_ITimer->ReadEClock(&ec);
    const uint64_t ticks = ((uint64_t)ec.ev_hi << 32) | (uint64_t)ec.ev_lo;
    return (ticks * 1000000ull / (uint64_t)s_EClockFreq) * 1000ull;
}

static void amicomp_count(uint32_t rc)
{
    s_calls++;
    if (rc != COMPERR_Success)
    {
        s_failures++;
        s_lastError = rc;
    }
}

// Intersects r with clip and the bitmap bounds; returns 0 when empty.
static int amicomp_clip(const amicomp_bitmap *dst, const amicomp_rect *clip, amicomp_rect *out)
{
    int32_t x0 = 0, y0 = 0, x1 = (int32_t)dst->w, y1 = (int32_t)dst->h;
    if (clip)
    {
        if (clip->x > x0)
            x0 = clip->x;
        if (clip->y > y0)
            y0 = clip->y;
        if (clip->x + clip->w < x1)
            x1 = clip->x + clip->w;
        if (clip->y + clip->h < y1)
            y1 = clip->y + clip->h;
    }
    if (x1 <= x0 || y1 <= y0)
        return 0;
    out->x = x0;
    out->y = y0;
    out->w = x1 - x0;
    out->h = y1 - y0;
    return 1;
}

amicomp_bitmap *amicomp_bitmap_create(uint32_t width, uint32_t height)
{
    if (!s_IGfx || width == 0 || height == 0)
        return NULL;
    amicomp_bitmap *b = (amicomp_bitmap *)IExec->AllocVecTags(
        sizeof(*b), AVT_Type, MEMF_PRIVATE, AVT_ClearWithValue, 0, TAG_END);
    if (!b)
        return NULL;
    b->bm = s_IGfx->AllocBitMapTags(width, height, 32,
        BMATags_PixelFormat, PIXF_A8R8G8B8,
        BMATags_Displayable, TRUE,
        s_friendBm ? BMATags_Friend : TAG_IGNORE, (uint32)s_friendBm,
        BMATags_Clear, TRUE,
        TAG_END);
    if (!b->bm)
    {
        IExec->FreeVec(b);
        return NULL;
    }
    b->w = width;
    b->h = height;
    s_liveBitmaps++;
    s_liveBytes += (uint64_t)width * height * 4;
    if (s_liveBitmaps > s_peakBitmaps)
        s_peakBitmaps = s_liveBitmaps;
    if (s_liveBytes > s_peakBytes)
        s_peakBytes = s_liveBytes;
    return b;
}

void amicomp_bitmap_destroy(amicomp_bitmap *b)
{
    if (!b)
        return;
    if (b->ramBm)
    {
        s_IGfx->WaitBlit();
        s_IGfx->FreeBitMap(b->ramBm);
        b->ramBm = NULL;
    }
    if (b->bm)
    {
        s_IGfx->WaitBlit();
        s_IGfx->FreeBitMap(b->bm);
        s_liveBitmaps--;
        s_liveBytes -= (uint64_t)b->w * b->h * 4;
    }
    IExec->FreeVec(b);
}

uint32_t amicomp_bitmap_width(const amicomp_bitmap *b)
{
    return b ? b->w : 0;
}

uint32_t amicomp_bitmap_height(const amicomp_bitmap *b)
{
    return b ? b->h : 0;
}

int amicomp_bitmap_upload(amicomp_bitmap *b, const uint32_t *argb, uint32_t pitch)
{
    if (!b || !argb)
        return 0;
    struct RastPort rp;
    s_IGfx->InitRastPort(&rp);
    rp.BitMap = b->bm;
    s_IGfx->WritePixelArray((uint8 *)argb, 0, 0, pitch * 4, PIXF_A8R8G8B8, &rp, 0, 0, b->w, b->h);
    return 1;
}

amicomp_bitmap *amicomp_bitmap_create15(uint32_t width, uint32_t height)
{
    if (!s_IGfx || width == 0 || height == 0)
        return NULL;
    amicomp_bitmap *b = (amicomp_bitmap *)IExec->AllocVecTags(
        sizeof(*b), AVT_Type, MEMF_PRIVATE, AVT_ClearWithValue, 0, TAG_END);
    if (!b)
        return NULL;
    b->bm = s_IGfx->AllocBitMapTags(width, height, 16,
        BMATags_PixelFormat, PIXF_R5G5B5,
        BMATags_Displayable, TRUE,
        BMATags_Clear, TRUE,
        TAG_END);
    if (!b->bm)
    {
        IExec->FreeVec(b);
        return NULL;
    }
    b->w = width;
    b->h = height;
    s_liveBitmaps++;
    s_liveBytes += (uint64_t)width * height * 4; // counted like the 32-bit ones
    return b;
}

int amicomp_bitmap_upload15(amicomp_bitmap *b, const uint16_t *rgb15, uint32_t pitch)
{
    if (!b || !rgb15)
        return 0;
    struct RastPort rp;
    s_IGfx->InitRastPort(&rp);
    rp.BitMap = b->bm;
    s_IGfx->WritePixelArray((uint8 *)rgb15, 0, 0, pitch * 2, PIXF_R5G5B5, &rp, 0, 0, b->w, b->h);
    return 1;
}

int amicomp_bitmap_upload15_rect(amicomp_bitmap *b, const uint16_t *rgb15, uint32_t pitch,
                                 uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (!b || !rgb15 || w == 0 || h == 0 || x + w > b->w || y + h > b->h)
        return 0;
    struct RastPort rp;
    s_IGfx->InitRastPort(&rp);
    rp.BitMap = b->bm;
    s_IGfx->WaitBlit(); // a full-frame stream blit may still be in flight
    s_IGfx->WritePixelArray((uint8 *)rgb15, x, y, pitch * 2, PIXF_R5G5B5, &rp, x, y, w, h);
    return 1;
}

int amicomp_bitmap_shift(amicomp_bitmap *b, int32_t dx, int32_t dy)
{
    if (!b || !b->bm)
        return 0;
    const int32_t w = (int32_t)b->w - (dx < 0 ? -dx : dx);
    const int32_t h = (int32_t)b->h - (dy < 0 ? -dy : dy);
    if (w <= 0 || h <= 0)
        return 0;
    // BltBitMap copies overlapping areas of one bitmap correctly
    s_IGfx->BltBitMap(b->bm, dx < 0 ? -dx : 0, dy < 0 ? -dy : 0, b->bm, dx > 0 ? dx : 0,
                      dy > 0 ? dy : 0, (WORD)w, (WORD)h, 0xC0, 0xFF, NULL);
    return 1;
}

int amicomp_bitmap_upload_rect(amicomp_bitmap *b, const uint32_t *argb, uint32_t pitch,
                               uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (!b || !argb || w == 0 || h == 0 || x + w > b->w || y + h > b->h)
        return 0;
    struct RastPort rp;
    s_IGfx->InitRastPort(&rp);
    rp.BitMap = b->bm;
    s_IGfx->WritePixelArray((uint8 *)argb, x, y, pitch * 4, PIXF_A8R8G8B8, &rp, x, y, w, h);
    return 1;
}

int amicomp_bitmap_stream15(amicomp_bitmap *b, const uint16_t *rgb15, uint32_t pitch)
{
    if (!b || !b->bm || !rgb15)
        return 0;
    amicomp_init_lut15();
    if (!b->ramBm)
    {
        b->ramBm = s_IGfx->AllocBitMapTags(b->w, b->h, 32,
            BMATags_PixelFormat, PIXF_A8R8G8B8,
            BMATags_UserPrivate, TRUE,
            BMATags_Friend, (uint32)b->bm,
            TAG_END);
        if (!b->ramBm)
            return amicomp_bitmap_upload15(b, rgb15, pitch);
    }
    // the previous frame's RAM -> VRAM copy may still be in flight
    s_IGfx->WaitBlit();
    APTR base = NULL;
    uint32 bpr = 0;
    APTR lock = s_IGfx->LockBitMapTags(b->ramBm,
        LBM_BaseAddress, (uint32)&base,
        LBM_BytesPerRow, (uint32)&bpr,
        TAG_END);
    if (!lock || !base || bpr == 0)
    {
        if (lock)
            s_IGfx->UnlockBitMap(lock);
        return amicomp_bitmap_upload15(b, rgb15, pitch);
    }
    const uint32_t w = b->w;
    const uint32_t h = b->h;
    uint8_t *dstRow = (uint8_t *)base;
    for (uint32_t y = 0; y < h; y++)
    {
        const uint16_t *sp = rgb15 + (size_t)y * pitch;
        uint32_t *dp = (uint32_t *)(dstRow + (size_t)y * bpr);
        uint32_t x = 0;
        for (; x + 4 <= w; x += 4)
        {
            const uint32_t c0 = sp[x + 0];
            const uint32_t c1 = sp[x + 1];
            const uint32_t c2 = sp[x + 2];
            const uint32_t c3 = sp[x + 3];
            dp[x + 0] = s_lutR5[(c0 >> 10) & 0x1Fu] | s_lutGB10[c0 & 0x3FFu];
            dp[x + 1] = s_lutR5[(c1 >> 10) & 0x1Fu] | s_lutGB10[c1 & 0x3FFu];
            dp[x + 2] = s_lutR5[(c2 >> 10) & 0x1Fu] | s_lutGB10[c2 & 0x3FFu];
            dp[x + 3] = s_lutR5[(c3 >> 10) & 0x1Fu] | s_lutGB10[c3 & 0x3FFu];
        }
        for (; x < w; x++)
        {
            const uint32_t c = sp[x];
            dp[x] = s_lutR5[(c >> 10) & 0x1Fu] | s_lutGB10[c & 0x3FFu];
        }
    }
    s_IGfx->UnlockBitMap(lock);
    s_IGfx->BltBitMap(b->ramBm, 0, 0, b->bm, 0, 0, (WORD)w, (WORD)h, 0xC0, 0xFF, NULL);
    return 1;
}

int amicomp_bitmap_read(
    amicomp_bitmap *b, int32_t x, int32_t y, uint32_t w, uint32_t h, uint32_t *argb)
{
    if (!b || !argb || x < 0 || y < 0 || (uint32_t)x + w > b->w || (uint32_t)y + h > b->h)
        return 0;
    struct RastPort rp;
    s_IGfx->InitRastPort(&rp);
    rp.BitMap = b->bm;
    s_IGfx->WaitBlit();
    s_IGfx->ReadPixelArray(&rp, x, y, (uint8 *)argb, 0, 0, w * 4, PIXF_A8R8G8B8, w, h);
    return 1;
}

// The tag pair that applies tint: Color1 modulation when the driver does it,
// otherwise the documented constant source alpha (the colour part is lost).
static uint32_t s_extraFlags; // XUO_COMP_HWONLY: COMPFLAG_HardwareOnly on every draw

static void amicomp_tint_tags(uint32_t tint, uint32_t *flags, uint32_t *tag, uint32_t *value)
{
    *flags |= s_extraFlags;
    *tag = TAG_IGNORE;
    *value = 0;
    if (tint == 0xFFFFFFFFu)
        return;
    if (s_tintOk)
    {
        *flags |= COMPFLAG_Color1Modulate;
        *tag = COMPTAG_Color1;
        *value = tint;
    }
    else if ((tint >> 24) != 0xFF)
    {
        *tag = COMPTAG_SrcAlpha;
        // integer 16.16 (no float: the e500v2 traps every FPU instruction)
        *value = ((tint >> 24) * COMP_FIX_ONE + 127u) / 255u;
    }
}

int amicomp_blit(
    amicomp_bitmap *src,
    amicomp_bitmap *dst,
    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
    float dx, float dy, float dw, float dh,
    const amicomp_rect *clip,
    uint32_t tint,
    enum amicomp_op op)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0.0f || dh <= 0.0f)
        return 0;
    // the touched area: the scaled source rectangle within clip
    amicomp_rect area;
    area.x = (int32_t)floorf(dx + 0.5f);
    area.y = (int32_t)floorf(dy + 0.5f);
    area.w = (int32_t)floorf(dx + dw + 0.5f) - area.x;
    area.h = (int32_t)floorf(dy + dh + 0.5f) - area.y;
    if (clip)
    {
        int32_t x1 = area.x + area.w, y1 = area.y + area.h;
        if (clip->x > area.x)
            area.x = clip->x;
        if (clip->y > area.y)
            area.y = clip->y;
        if (clip->x + clip->w < x1)
            x1 = clip->x + clip->w;
        if (clip->y + clip->h < y1)
            y1 = clip->y + clip->h;
        area.w = x1 - area.x;
        area.h = y1 - area.y;
    }
    amicomp_rect c;
    if (area.w <= 0 || area.h <= 0 || !amicomp_clip(dst, &area, &c))
        return 1;

    uint32_t flags = 0, tintTag, tintValue;
    amicomp_tint_tags(tint, &flags, &tintTag, &tintValue);
    if (op == AMICOMP_COPY)
        flags |= COMPFLAG_IgnoreDestAlpha;

    const uint64_t t0 = amicomp_ns();

    uint32_t rc = s_IGfx->CompositeTags(amicomp_operator(op), src->bm, dst->bm,
        COMPTAG_SrcX, sx,
        COMPTAG_SrcY, sy,
        COMPTAG_SrcWidth, sw,
        COMPTAG_SrcHeight, sh,
        COMPTAG_ScaleX, COMP_FLOAT_TO_FIX(dw / (float)sw),
        COMPTAG_ScaleY, COMP_FLOAT_TO_FIX(dh / (float)sh),
        COMPTAG_OffsetX, (int32_t)floorf(dx + 0.5f),
        COMPTAG_OffsetY, (int32_t)floorf(dy + 0.5f),
        COMPTAG_DestX, c.x,
        COMPTAG_DestY, c.y,
        COMPTAG_DestWidth, c.w,
        COMPTAG_DestHeight, c.h,
        COMPTAG_Flags, flags,
        tintTag, tintValue,
        TAG_END);

    s_compNs += amicomp_ns() - t0;
    amicomp_count(rc);
    return rc == COMPERR_Success;
}

int amicomp_blit_1to1(
    amicomp_bitmap *src,
    amicomp_bitmap *dst,
    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
    int32_t dx, int32_t dy,
    const amicomp_rect *clip,
    uint32_t tint,
    enum amicomp_op op)
{
    if (!src || !dst || sw <= 0 || sh <= 0)
        return 0;
    amicomp_rect area = { dx, dy, sw, sh };
    if (clip)
    {
        int32_t x1 = area.x + area.w, y1 = area.y + area.h;
        if (clip->x > area.x)
            area.x = clip->x;
        if (clip->y > area.y)
            area.y = clip->y;
        if (clip->x + clip->w < x1)
            x1 = clip->x + clip->w;
        if (clip->y + clip->h < y1)
            y1 = clip->y + clip->h;
        area.w = x1 - area.x;
        area.h = y1 - area.y;
    }
    amicomp_rect c;
    if (area.w <= 0 || area.h <= 0 || !amicomp_clip(dst, &area, &c))
        return 1;

    uint32_t flags = 0, tintTag, tintValue;
    amicomp_tint_tags(tint, &flags, &tintTag, &tintValue);
    if (op == AMICOMP_COPY)
        flags |= COMPFLAG_IgnoreDestAlpha;

    const uint64_t t0 = amicomp_ns();
    uint32_t rc = s_IGfx->CompositeTags(amicomp_operator(op), src->bm, dst->bm,
        COMPTAG_SrcX, sx,
        COMPTAG_SrcY, sy,
        COMPTAG_SrcWidth, sw,
        COMPTAG_SrcHeight, sh,
        COMPTAG_ScaleX, COMP_FIX_ONE,
        COMPTAG_ScaleY, COMP_FIX_ONE,
        COMPTAG_OffsetX, dx,
        COMPTAG_OffsetY, dy,
        COMPTAG_DestX, c.x,
        COMPTAG_DestY, c.y,
        COMPTAG_DestWidth, c.w,
        COMPTAG_DestHeight, c.h,
        COMPTAG_Flags, flags,
        tintTag, tintValue,
        TAG_END);
    s_compNs += amicomp_ns() - t0;
    amicomp_count(rc);
    return rc == COMPERR_Success;
}

int amicomp_triangles(
    amicomp_bitmap *src,
    amicomp_bitmap *dst,
    const amicomp_vertex *verts,
    uint32_t count,
    const amicomp_rect *clip,
    uint32_t tint,
    enum amicomp_op op)
{
    if (!src || !dst || !verts || count < 3)
        return 0;
    amicomp_rect c;
    if (!amicomp_clip(dst, clip, &c))
        return 1;
    // never hand the driver non-finite or far-off coordinates: a bad vertex
    // batch is the prime suspect for a GPU hang that takes the system down
    for (uint32_t i = 0; i < count; i++)
    {
        const amicomp_vertex *v = &verts[i];
        if (!isfinite(v->x) || !isfinite(v->y) || !isfinite(v->s) || !isfinite(v->t) ||
            fabsf(v->x) > 8192.0f || fabsf(v->y) > 8192.0f || v->s < -1.0f || v->t < -1.0f ||
            v->s > (float)src->w + 1.0f || v->t > (float)src->h + 1.0f)
        {
            s_rejected++;
            return 0;
        }
    }

    uint32_t flags = 0, tintTag, tintValue;
    amicomp_tint_tags(tint, &flags, &tintTag, &tintValue);
    if (op == AMICOMP_COPY)
        flags |= COMPFLAG_IgnoreDestAlpha;

    const uint64_t t0 = amicomp_ns();

    uint32_t rc = s_IGfx->CompositeTags(amicomp_operator(op), src->bm, dst->bm,
        COMPTAG_VertexArray, (uint32)verts,
        COMPTAG_VertexFormat, COMPVF_STW0_Present,
        COMPTAG_NumTriangles, count / 3,
        COMPTAG_DestX, c.x,
        COMPTAG_DestY, c.y,
        COMPTAG_DestWidth, c.w,
        COMPTAG_DestHeight, c.h,
        COMPTAG_Flags, flags,
        tintTag, tintValue,
        TAG_END);

    s_compNs += amicomp_ns() - t0;
    amicomp_count(rc);
    return rc == COMPERR_Success;
}

// Solid-colour 1x1 bitmaps for fills when the hardware cannot tint.
#define AMICOMP_SOLID_CACHE 32
static struct
{
    uint32_t argb;
    amicomp_bitmap *bm;
} s_solid[AMICOMP_SOLID_CACHE];
static uint32_t s_solidNext;

static amicomp_bitmap *amicomp_solid(uint32_t argb)
{
    for (uint32_t i = 0; i < AMICOMP_SOLID_CACHE; i++)
    {
        if (s_solid[i].bm && s_solid[i].argb == argb)
            return s_solid[i].bm;
    }
    const uint32_t slot = s_solidNext++ % AMICOMP_SOLID_CACHE;
    if (!s_solid[slot].bm)
        s_solid[slot].bm = amicomp_bitmap_create(1, 1);
    if (!s_solid[slot].bm)
        return NULL;
    s_solid[slot].argb = argb;
    amicomp_bitmap_upload(s_solid[slot].bm, &argb, 1);
    return s_solid[slot].bm;
}

int amicomp_fill(
    amicomp_bitmap *dst,
    const amicomp_rect *rect,
    const amicomp_rect *clip,
    uint32_t argb,
    enum amicomp_op op)
{
    if (!dst || !rect)
        return 0;
    // the fill touches rect intersected with clip (bitmap bounds are applied
    // by amicomp_triangles)
    int32_t x0 = rect->x, y0 = rect->y, x1 = rect->x + rect->w, y1 = rect->y + rect->h;
    if (clip)
    {
        if (clip->x > x0)
            x0 = clip->x;
        if (clip->y > y0)
            y0 = clip->y;
        if (clip->x + clip->w < x1)
            x1 = clip->x + clip->w;
        if (clip->y + clip->h < y1)
            y1 = clip->y + clip->h;
    }
    if (x1 <= x0 || y1 <= y0)
        return 1;
    const amicomp_rect both = { x0, y0, x1 - x0, y1 - y0 };

    amicomp_bitmap *src = s_tintOk ? s_white : amicomp_solid(argb);
    if (!src)
        return 0;
    return amicomp_blit(src, dst, 0, 0, 1, 1,
        (float)both.x, (float)both.y, (float)both.w, (float)both.h,
        &both, s_tintOk ? argb : 0xFFFFFFFFu, op);
}

struct amicomp_present_data
{
    struct BitMap *src;
    int32_t w, h;
    int32_t offsetX, offsetY;
    uint32_t rc;
};

// Called by DoHookClipRects once per visible clip rectangle of the window.
static uint32 amicomp_present_hook(
    struct Hook *hook, struct RastPort *rp, struct BackFillMessage *msg)
{
    struct amicomp_present_data *d = (struct amicomp_present_data *)hook->h_Data;
    d->rc = s_IGfx->CompositeTags(COMPOSITE_Src, d->src, rp->BitMap,
        COMPTAG_SrcWidth, d->w,
        COMPTAG_SrcHeight, d->h,
        COMPTAG_OffsetX, msg->Bounds.MinX - (msg->OffsetX - d->offsetX),
        COMPTAG_OffsetY, msg->Bounds.MinY - (msg->OffsetY - d->offsetY),
        COMPTAG_DestX, msg->Bounds.MinX,
        COMPTAG_DestY, msg->Bounds.MinY,
        COMPTAG_DestWidth, msg->Bounds.MaxX - msg->Bounds.MinX + 1,
        COMPTAG_DestHeight, msg->Bounds.MaxY - msg->Bounds.MinY + 1,
        COMPTAG_Flags, COMPFLAG_IgnoreDestAlpha,
        TAG_END);
    return 0;
}

int amicomp_present(amicomp_bitmap *src, void *intuitionWindow, uint32_t w, uint32_t h)
{
    struct Window *win = (struct Window *)intuitionWindow;
    if (!src || !win || !win->RPort)
        return 0;
    const int32_t innerW = win->Width - win->BorderLeft - win->BorderRight;
    const int32_t innerH = win->Height - win->BorderTop - win->BorderBottom;
    if (w > src->w)
        w = src->w;
    if (h > src->h)
        h = src->h;
    if ((int32_t)w > innerW)
        w = (uint32_t)innerW;
    if ((int32_t)h > innerH)
        h = (uint32_t)innerH;
    if ((int32_t)w <= 0 || (int32_t)h <= 0)
        return 1;

    struct amicomp_present_data d;
    d.src = src->bm;
    d.w = (int32_t)w;
    d.h = (int32_t)h;
    d.offsetX = win->BorderLeft;
    d.offsetY = win->BorderTop;
    d.rc = COMPERR_Success;

    struct Rectangle rect;
    rect.MinX = win->BorderLeft;
    rect.MinY = win->BorderTop;
    rect.MaxX = win->BorderLeft + (int32_t)w - 1;
    rect.MaxY = win->BorderTop + (int32_t)h - 1;

    struct Hook hook;
    memset(&hook, 0, sizeof(hook));
    hook.h_Entry = (HOOKFUNC)amicomp_present_hook;
    hook.h_Data = &d;
    s_ILayers->DoHookClipRects(&hook, win->RPort, &rect);
    amicomp_count(d.rc);
    return d.rc == COMPERR_Success;
}

int amicomp_getvar(const char *name, char *buf, uint32_t size)
{
    if (!buf || size == 0)
        return 0;
    buf[0] = 0;
    return IDOS->GetVar(name, buf, size, GVF_GLOBAL_ONLY) >= 0;
}

uint32_t amicomp_live_kib(void)
{
    return (uint32_t)(s_liveBytes >> 10);
}

void amicomp_debug(const char *line)
{
    IExec->DebugPrintF("%s\n", line);
}

uint32_t amicomp_take_comp_us(void)
{
    const uint32_t us = (uint32_t)(s_compNs / 1000u);
    s_compNs = 0;
    return us;
}

void amicomp_take_memstats(
    uint32_t *liveBitmaps, uint32_t *peakBitmaps, uint32_t *liveKiB, uint32_t *peakKiB,
    uint32_t *rejected)
{
    *liveBitmaps = s_liveBitmaps;
    *peakBitmaps = s_peakBitmaps;
    *liveKiB = (uint32_t)(s_liveBytes >> 10);
    *peakKiB = (uint32_t)(s_peakBytes >> 10);
    *rejected = s_rejected;
    s_rejected = 0;
}

void amicomp_take_stats(uint32_t *calls, uint32_t *failures, uint32_t *lastError)
{
    if (calls)
        *calls = s_calls;
    if (failures)
        *failures = s_failures;
    if (lastError)
        *lastError = s_lastError;
    s_calls = s_failures = 0;
}

// One self-test: composite white into a black 4x4 bitmap, read the centre
// back and compare its RGB with want (+-16 per channel).
enum { PROBE_RECT, PROBE_VERTEX, PROBE_TINT };
static int amicomp_probe(int kind, uint32_t want)
{
    amicomp_bitmap *dst = amicomp_bitmap_create(4, 4);
    if (!dst || !s_white)
    {
        amicomp_bitmap_destroy(dst);
        return 0;
    }
    uint32_t rc;
    if (kind == PROBE_VERTEX)
    {
        const amicomp_vertex v[6] = {
            { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f }, { 4.0f, 0.0f, 1.0f, 0.0f, 1.0f },
            { 0.0f, 4.0f, 0.0f, 1.0f, 1.0f }, { 4.0f, 0.0f, 1.0f, 0.0f, 1.0f },
            { 4.0f, 4.0f, 1.0f, 1.0f, 1.0f }, { 0.0f, 4.0f, 0.0f, 1.0f, 1.0f },
        };
        const uint64_t t0 = amicomp_ns();
        rc = s_IGfx->CompositeTags(COMPOSITE_Src, s_white->bm, dst->bm,
            COMPTAG_VertexArray, (uint32)v,
            COMPTAG_VertexFormat, COMPVF_STW0_Present,
            COMPTAG_NumTriangles, 2,
            COMPTAG_DestX, 0, COMPTAG_DestY, 0, COMPTAG_DestWidth, 4, COMPTAG_DestHeight, 4,
            COMPTAG_Flags, COMPFLAG_IgnoreDestAlpha,
            TAG_END);
        s_compNs += amicomp_ns() - t0;
    }
    else
    {
        const uint32_t flags = COMPFLAG_IgnoreDestAlpha |
                               (kind == PROBE_TINT ? COMPFLAG_Color1Modulate : 0);
        const uint64_t t0 = amicomp_ns();
        rc = s_IGfx->CompositeTags(COMPOSITE_Src, s_white->bm, dst->bm,
            COMPTAG_SrcWidth, 1, COMPTAG_SrcHeight, 1,
            COMPTAG_ScaleX, COMP_FLOAT_TO_FIX(4.0f), COMPTAG_ScaleY, COMP_FLOAT_TO_FIX(4.0f),
            COMPTAG_DestX, 0, COMPTAG_DestY, 0, COMPTAG_DestWidth, 4, COMPTAG_DestHeight, 4,
            COMPTAG_Flags, flags,
            kind == PROBE_TINT ? COMPTAG_Color1 : TAG_IGNORE, 0xFFFF0000u,
            TAG_END);
        s_compNs += amicomp_ns() - t0;
    }
    uint32_t px[4] = { 0, 0, 0, 0 };
    int ok = 0;
    if (rc == COMPERR_Success && amicomp_bitmap_read(dst, 1, 1, 2, 2, px))
    {
        ok = 1;
        for (int shift = 0; shift <= 16; shift += 8)
        {
            const int got = (int)((px[0] >> shift) & 0xFF), exp = (int)((want >> shift) & 0xFF);
            if (got - exp > 16 || exp - got > 16)
                ok = 0;
        }
    }
    amicomp_bitmap_destroy(dst);
    return ok;
}

int amicomp_init(void *intuitionWindow)
{
    if (s_IGfx)
        return 1;
    struct Window *win = (struct Window *)intuitionWindow;
    s_friendBm = (win && win->WScreen) ? win->WScreen->RastPort.BitMap : NULL;
    s_statsEnabled = getenv("XUO_COMP_STATS") != NULL;
    s_GfxBase = IExec->OpenLibrary((CONST_STRPTR)"graphics.library", 54);
    s_LayersBase = IExec->OpenLibrary((CONST_STRPTR)"layers.library", 53);
    if (s_GfxBase)
        s_IGfx = (struct GraphicsIFace *)IExec->GetInterface(s_GfxBase, (CONST_STRPTR)"main", 1, NULL);
    if (s_LayersBase)
        s_ILayers = (struct LayersIFace *)IExec->GetInterface(s_LayersBase, (CONST_STRPTR)"main", 1, NULL);
    if (!s_IGfx || !s_ILayers)
    {
        amicomp_shutdown();
        return 0;
    }
    if (s_statsEnabled)
    {
        s_TimerPort = (struct MsgPort *)IExec->AllocSysObjectTags(ASOT_PORT, TAG_END);
        if (s_TimerPort)
        {
            s_TimerReq = (struct TimeRequest *)IExec->AllocSysObjectTags(ASOT_IOREQUEST,
                ASOIOR_Size, sizeof(struct TimeRequest),
                ASOIOR_ReplyPort, (uint32)s_TimerPort,
                TAG_END);
            if (s_TimerReq &&
                IExec->OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ,
                                  (struct IORequest *)s_TimerReq, 0) == 0)
            {
                s_ITimer = (struct TimerIFace *)IExec->GetInterface(
                    (struct Library *)s_TimerReq->Request.io_Device, (CONST_STRPTR)"main", 1, NULL);
                if (s_ITimer)
                {
                    struct EClockVal ec;
                    s_EClockFreq = s_ITimer->ReadEClock(&ec);
                }
            }
            else if (s_TimerReq)
            {
                IExec->FreeSysObject(ASOT_IOREQUEST, s_TimerReq);
                s_TimerReq = NULL;
            }
        }
    }
    amicomp_init_lut15();
    s_white = amicomp_bitmap_create(1, 1);
    if (s_white)
    {
        const uint32_t white = 0xFFFFFFFFu;
        amicomp_bitmap_upload(s_white, &white, 1);
    }
    s_rectOk = amicomp_probe(PROBE_RECT, 0xFFFFFFu);
    s_vertexOk = amicomp_probe(PROBE_VERTEX, 0xFFFFFFu);
    if (getenv("XUO_COMP_HWONLY"))
        s_extraFlags |= COMPFLAG_HardwareOnly; // a software fallback fails instead
    if (getenv("XUO_COMP_NO_TRIANGLES"))
        s_vertexOk = 0; // bisecting switch: rectangle mode only
    s_tintOk = amicomp_probe(PROBE_TINT, 0xFF0000u);
    s_calls = s_failures = s_lastError = 0;
    return 1;
}

int amicomp_rect_supported(void)
{
    return s_rectOk;
}

int amicomp_vertex_supported(void)
{
    return s_vertexOk;
}

int amicomp_tint_supported(void)
{
    return s_tintOk;
}

void amicomp_shutdown(void)
{
    for (uint32_t i = 0; i < AMICOMP_SOLID_CACHE; i++)
    {
        amicomp_bitmap_destroy(s_solid[i].bm);
        s_solid[i].bm = NULL;
    }
    amicomp_bitmap_destroy(s_white);
    s_white = NULL;
    if (s_ITimer)
    {
        IExec->DropInterface((struct Interface *)s_ITimer);
        s_ITimer = NULL;
    }
    if (s_TimerReq)
    {
        IExec->CloseDevice((struct IORequest *)s_TimerReq);
        IExec->FreeSysObject(ASOT_IOREQUEST, s_TimerReq);
        s_TimerReq = NULL;
    }
    if (s_TimerPort)
    {
        IExec->FreeSysObject(ASOT_PORT, s_TimerPort);
        s_TimerPort = NULL;
    }
    s_EClockFreq = 0;
    s_friendBm = NULL;
    if (s_ILayers)
        IExec->DropInterface((struct Interface *)s_ILayers);
    if (s_IGfx)
        IExec->DropInterface((struct Interface *)s_IGfx);
    if (s_LayersBase)
        IExec->CloseLibrary(s_LayersBase);
    if (s_GfxBase)
        IExec->CloseLibrary(s_GfxBase);
    s_ILayers = NULL;
    s_IGfx = NULL;
    s_LayersBase = NULL;
    s_GfxBase = NULL;
    s_rectOk = s_vertexOk = s_tintOk = 0;
}

#if defined(__SPE__)
// The SPE SDK's libSDL3.a (clib4-spe) references SDL's MiniGL hook without
// providing it; this client never creates a GL context.
void OS4_SetMiniGLFunctions(void *device)
{
    (void)device;
}
#endif
