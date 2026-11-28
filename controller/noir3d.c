/*
 * noir3d - capture of the game's software-rendered 3D character polygons.
 *
 * The "Spriter" 3D renderer transforms, lights and clips each textured
 * triangle/quad of a character model into one global polygon record at
 * 0x49EC04 and then calls a span filler (0x40C218, or 0x40BA00 in the
 * alternative mode) that draws it into the 640x432 work buffer with a 1/z
 * test.  patch_noir.py points the four calls to those fillers at the stubs
 * below, which copy the polygon - and, once per frame, the texture pages and
 * the shade table it uses - into the capture slot that travels with the
 * current frame (see gfx_present in noirgfx.c) before running the original
 * filler.  noirgfx.c's render thread redraws the polygons on the GPU.
 *
 * Runs on the game's thread inside the renderer: plain memory copies only,
 * no system or driver calls and no floating point.
 */
#include "noirext.h"

/* Clipped polygon record built by 0x40B31C / 0x40B5DC (see TECHNICAL.md). */
#define POLY            ((const u8 *)0x49EC04)
#define POLY_PAGE       0x14        /* u32 texture page 0..3 */
#define POLY_COUNT      0x18        /* u32 vertex count */
#define POLY_SHADE      0x1C        /* u8[8] shade row per vertex */
#define POLY_X          0x2C        /* float[8] screen x (work buffer pixels) */
#define POLY_Y          0x4C        /* float[8] screen y */
#define POLY_Z          0x6C        /* float[8] view-space depth */
#define POLY_U          0x8C        /* float[8] texel u (0..256) */
#define POLY_V          0xAC        /* float[8] texel v */
#define TEX_BASE        (*(const u8 *const *)0x49EBD0)   /* model's 4 x 64 KB pages */
#define DRAW_BUF        (*(const void *const *)0x472D9C) /* buffer the filler draws into */
#define WORK_BUF        (*(const void *const *)0x4772F4) /* 640x432 frame work buffer */
#define SHADE_TABLE     ((const u16 *)0x49BFD0)          /* 22 x 256 16-bit colours */

R3SLOT *volatile r3d_cur;           /* slot of the frame being drawn, 0 = capture off */

static void copy32(void *dst, const void *src, u32 bytes)
{
    u32 *d = (u32 *)dst;
    const u32 *s = (const u32 *)src;
    for (bytes >>= 2; bytes; bytes--)
        *d++ = *s++;
}

void r3d_capture(void)
{
    R3SLOT *s = r3d_cur;
    if (!s)
        return;
    if (DRAW_BUF != WORK_BUF) {             /* drawing somewhere we don't present */
        s->foreign++;
        return;
    }
    const u8 *p = POLY;
    u32 n = *(const u32 *)(p + POLY_COUNT), page = *(const u32 *)(p + POLY_PAGE);
    const u8 *base = TEX_BASE;
    if (n < 3 || n > 8 || page > 3 || !base)
        return;
    if (s->npolys >= R3D_MAXP) {
        s->dropped++;
        return;
    }
    u32 m = 0;
    while (m < s->nmats && s->mat_base[m] != (u32)base)
        m++;
    if (m == s->nmats) {
        if (m >= R3D_MAXMAT) {
            s->dropped++;
            return;
        }
        s->mat_base[m] = (u32)base;
        for (int k = 0; k < 4; k++)
            s->page_ok[m][k] = 0;
        copy32(s->shade[m], SHADE_TABLE, R3D_SHADE_ROWS * 256 * 2);
        s->nmats = m + 1;
    }
    if (!s->page_ok[m][page]) {
        copy32(s->pages[m * 4 + page], base + page * 0x10000, 0x10000);
        s->page_ok[m][page] = 1;
    }
    R3POLY *o = &s->polys[s->npolys++];
    o->n = (u8)n;
    o->page = (u8)(m * 4 + page);
    copy32(o->x, p + POLY_X, n * 4);
    copy32(o->y, p + POLY_Y, n * 4);
    copy32(o->z, p + POLY_Z, n * 4);
    copy32(o->u, p + POLY_U, n * 4);
    copy32(o->v, p + POLY_V, n * 4);
    for (u32 i = 0; i < n; i++)
        o->s[i] = p[POLY_SHADE + i];
}

/* Entered by "call" from the game in place of the span fillers; capture, then
 * continue into the original filler with all registers and flags intact. */
__asm__(
    ".text\n"
    ".globl _r3d_hook_a\n"
    "_r3d_hook_a:\n"                /* replaces call 0x40C218 */
    "  pushfl\n  pushal\n  cld\n  call _r3d_capture\n  popal\n  popfl\n"
    "  pushl $0x40C218\n  ret\n"
    ".globl _r3d_hook_b\n"
    "_r3d_hook_b:\n"                /* replaces call 0x40BA00 */
    "  pushfl\n  pushal\n  cld\n  call _r3d_capture\n  popal\n  popfl\n"
    "  pushl $0x40BA00\n  ret\n");
