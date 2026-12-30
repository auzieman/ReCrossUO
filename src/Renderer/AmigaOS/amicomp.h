// SPDX-License-Identifier: AGPL-3.0-or-later
//
// amicomp: a small C layer over graphics.library CompositeTags() for AmigaOS 4.
//
// GPU 2D drawing without OpenGL: displayable ARGB bitmaps as textures and
// render targets, textured triangles, tinted fills and a layer-aware present
// into an Intuition window. It includes no AmigaOS headers in this interface,
// so C++ code with its own Rectangle/Window/Point names can use it. It opens
// its own library interfaces and does not depend on SDL's.

#ifndef AMICOMP_H
#define AMICOMP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct amicomp_bitmap amicomp_bitmap;

enum amicomp_op
{
    AMICOMP_OVER = 0, // source over destination (straight alpha)
    AMICOMP_COPY,     // replace destination
    AMICOMP_ADD,      // additive
    // CPU world raster only (RenderDraw_Compositing.cpp), never passed to
    // CompositeTags: spectral creatures (wraiths, ghosts) multiply the scene
    // by a grey made from the texel's red channel, as GL's ZERO/SRC_COLOR
    // (x1.5) and ZERO/ONE_MINUS_SRC_COLOR (x0.5) blends do
    AMICOMP_SPECTRAL,
    AMICOMP_SPECTRAL_SPECIAL,
};

// One vertex of a textured triangle: x/y in destination pixels, s/t in source
// pixels (not 0..1), w = 1.0f unless perspective is wanted.
typedef struct amicomp_vertex
{
    float x, y;
    float s, t, w;
} amicomp_vertex;

typedef struct amicomp_rect
{
    int32_t x, y, w, h;
} amicomp_rect;

// intuitionWindow: struct Window * (may be NULL; it only seeds the friend
// screen). Returns 0 when graphics.library/layers.library cannot be opened.
int amicomp_init(void *intuitionWindow);
void amicomp_shutdown(void);

// Results of the init self-tests (1 = the operation produced the expected
// pixel): rectangle mode, vertex-array (triangle) mode, Color1 tinting.
int amicomp_rect_supported(void);
int amicomp_vertex_supported(void);
int amicomp_tint_supported(void);

amicomp_bitmap *amicomp_bitmap_create(uint32_t width, uint32_t height);
void amicomp_bitmap_destroy(amicomp_bitmap *bm);
uint32_t amicomp_bitmap_width(const amicomp_bitmap *bm);
uint32_t amicomp_bitmap_height(const amicomp_bitmap *bm);

// A displayable 15-bit (PIXF_R5G5B5) bitmap and its upload: 0RRRRRGGGGGBBBBB
// words, pitch in pixels. Half the memory traffic of ARGB.
amicomp_bitmap *amicomp_bitmap_create15(uint32_t width, uint32_t height);
int amicomp_bitmap_upload15(amicomp_bitmap *bm, const uint16_t *rgb15, uint32_t pitch);

// SDK CompositeYUVBlitStream pattern: a BMATags_UserPrivate RAM staging
// bitmap paired with a VRAM displayable bitmap. Expands 15-bit 0RRRRRGGGGGBBBBB
// rows through an L1-resident 4 KB LUT into the locked RAM bitmap, then DMAs
// RAM -> VRAM via IGraphics->BltBitMap(..., 0xC0, 0xFF, NULL).
int amicomp_bitmap_stream15(amicomp_bitmap *vramBm, const uint16_t *rgb15, uint32_t pitch);

// argb: 0xAARRGGBB words, pitch in pixels.
int amicomp_bitmap_upload(amicomp_bitmap *bm, const uint32_t *argb, uint32_t pitch);
// sub-rectangles: pixel (x,y) of the source buffer (pitch in pixels) goes to
// (x,y) of the bitmap
int amicomp_bitmap_upload15_rect(amicomp_bitmap *bm, const uint16_t *rgb15, uint32_t pitch,
                                 uint32_t x, uint32_t y, uint32_t w, uint32_t h);
// moves the bitmap's content by (dx,dy) pixels (one blit; the exposed edges
// keep stale pixels for the caller to upload over)
int amicomp_bitmap_shift(amicomp_bitmap *bm, int32_t dx, int32_t dy);
int amicomp_bitmap_upload_rect(amicomp_bitmap *bm, const uint32_t *argb, uint32_t pitch,
                               uint32_t x, uint32_t y, uint32_t w, uint32_t h);
int amicomp_bitmap_read(
    amicomp_bitmap *bm, int32_t x, int32_t y, uint32_t w, uint32_t h, uint32_t *argb);

// Draws count/3 triangles of src onto dst. clip limits the touched pixels.
// tint (0xAARRGGBB) multiplies every source pixel; 0xFFFFFFFF = no tint.
int amicomp_triangles(
    amicomp_bitmap *src,
    amicomp_bitmap *dst,
    const amicomp_vertex *verts,
    uint32_t count,
    const amicomp_rect *clip,
    uint32_t tint,
    enum amicomp_op op);

// Rectangle mode: the source rectangle (sx,sy,sw,sh) scaled onto (dx,dy,dw,dh).
// No mirroring or rotation; works on drivers without vertex-array support.
int amicomp_blit(
    amicomp_bitmap *src,
    amicomp_bitmap *dst,
    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
    float dx, float dy, float dw, float dh,
    const amicomp_rect *clip,
    uint32_t tint,
    enum amicomp_op op);

// amicomp_blit at 1:1 scale with integer coordinates and no float math at
// all (the A1222's e500v2 traps every classic FPU instruction).
int amicomp_blit_1to1(
    amicomp_bitmap *src,
    amicomp_bitmap *dst,
    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
    int32_t dx, int32_t dy,
    const amicomp_rect *clip,
    uint32_t tint,
    enum amicomp_op op);

// Fills rect (clipped by clip) with argb using op.
int amicomp_fill(
    amicomp_bitmap *dst,
    const amicomp_rect *rect,
    const amicomp_rect *clip,
    uint32_t argb,
    enum amicomp_op op);

// Copies src (w x h from 0,0) into the window's inner area through the
// window's clip rectangles, so overlapping windows stay intact.
int amicomp_present(amicomp_bitmap *src, void *intuitionWindow, uint32_t w, uint32_t h);

// Counters since the last call (calls issued, calls that failed).
void amicomp_take_stats(uint32_t *calls, uint32_t *failures, uint32_t *lastError);

// Reads ENV:name live (clib4's getenv only sees the environment as it was at
// startup). Returns 0 when the variable is not set.
int amicomp_getvar(const char *name, char *buf, uint32_t size);

// Microseconds spent inside CompositeTags since the last call.
uint32_t amicomp_take_comp_us(void);

// Live bitmap memory in KiB (what the texture cache costs right now).
uint32_t amicomp_live_kib(void);

// Writes one line to the kernel debug output (the serial port on the A1222),
// which survives a hang that takes the system down.
void amicomp_debug(const char *line);

// Live and peak bitmap count and size (KiB), plus triangle batches refused
// by the coordinate sanity check since the last call.
void amicomp_take_memstats(
    uint32_t *liveBitmaps, uint32_t *peakBitmaps, uint32_t *liveKiB, uint32_t *peakKiB,
    uint32_t *rejected);

#ifdef __cplusplus
}
#endif

#endif
