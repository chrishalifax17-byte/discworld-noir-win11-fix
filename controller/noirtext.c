/*
 * noirtext - capture of the letters the game draws, for HD text.
 *
 * Text is a list of objects, one per character, whose images are small 16-bit
 * bitmaps (0xF81F = transparent; pixels equal to the font's base colour are
 * replaced by the text colour).  DrawObject (0x423524) calls a writer through
 * a table indexed by draw type: 0x05 (text) and 0x45 (clipped text).
 * patch_noir.py points those two table entries at the stubs below, which copy
 * the letter's position, colours and pixels into the capture slot of the frame
 * being drawn and continue into the original writer.  noirgfx.c redraws the
 * letters at output resolution.
 *
 * Game thread, inside the renderer: plain memory copies only.
 */
#include "noirext.h"

#define TEXT_BASE_COLOUR (*(const u16 *)0x5C8F10)   /* g_t3fontBaseColor */

TXSLOT *volatile txt_cur;          /* slot of the frame being drawn, 0 = capture off */

/* obj = DRAWOBJECT (ebp), src = letter pixels (esi), colour = text colour (bx). */
void txt_capture(const u8 *obj, const u16 *src, u32 colour)
{
    TXSLOT *s = txt_cur;
    if (!s || !src)
        return;
    int lclip = *(const int *)(obj + 0x1C), tclip = *(const int *)(obj + 0x24);
    int bclip = *(const int *)(obj + 0x28);
    int w = *(const int *)(obj + 0x0C);
    int h = *(const int *)(obj + 0x10) + bclip;     /* DrawObject already took off botClip */
    int x = *(const s16 *)(obj + 0x2C) - lclip;     /* clipped position -> letter origin */
    int y = *(const s16 *)(obj + 0x2E) - tclip;
    if (w <= 0 || h <= 0 || w > TX_MAXDIM || h > TX_MAXDIM)
        return;
    /* the same letter is drawn once per dirty rectangle it touches */
    for (u32 i = s->n > 32 ? s->n - 32 : 0; i < s->n; i++)
        if (s->g[i].src == (u32)src && s->g[i].x == x && s->g[i].y == y)
            return;
    u32 np = (u32)(w * h);
    if (s->n >= TX_MAXG || s->used + np > TX_POOL) {
        s->dropped++;
        return;
    }
    TXGLYPH *g = &s->g[s->n++];
    g->x = (s16)x;
    g->y = (s16)y;
    g->w = (u16)w;
    g->h = (u16)h;
    g->src = (u32)src;
    g->off = s->used;
    g->base = TEXT_BASE_COLOUR;
    g->colour = (u16)colour;
    u16 *d = s->px + s->used;
    for (u32 i = 0; i < np; i++)
        d[i] = src[i];
    s->used += np;
}

/* Entered by "call [type*4 + 0x47F5E4]" from DrawObject in place of the text
 * writers; capture, then continue into the original writer untouched. */
__asm__(
    ".text\n"
    ".globl _txt_hook_a\n"
    "_txt_hook_a:\n"                /* type 0x05 -> 0x4163BA */
    "  pushfl\n  pushal\n  cld\n"
    "  pushl %ebx\n  pushl %esi\n  pushl %ebp\n  call _txt_capture\n  addl $12, %esp\n"
    "  popal\n  popfl\n  pushl $0x4163BA\n  ret\n"
    ".globl _txt_hook_b\n"
    "_txt_hook_b:\n"                /* type 0x45 -> 0x41640D */
    "  pushfl\n  pushal\n  cld\n"
    "  pushl %ebx\n  pushl %esi\n  pushl %ebp\n  call _txt_capture\n  addl $12, %esp\n"
    "  popal\n  popfl\n  pushl $0x41640D\n  ret\n");
