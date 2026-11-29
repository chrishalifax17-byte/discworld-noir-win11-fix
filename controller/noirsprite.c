/*
 * noirsprite - capture of the 2D pictures the game draws (menus, notebook
 * entries, icons, objects, animation layers), for AI-upscaled HD art.
 *
 * DrawObject (0x423524) calls the pixel writer through a table indexed by
 * draw type.  patch_noir.py points the entries for plain pictures - 0x01/0x02
 * (transparent sprite) and 0x08 (opaque), each also with clipping (+0x40) - at
 * the stubs below, which record the picture's image handle and position into
 * the frame's capture slot and continue into the original writer.  noirgfx.c
 * looks for remaster\sprites\hd\<handle>.png and draws it in the picture's
 * place.  Full-screen backgrounds are left to the HD background path.
 *
 * Game thread, inside the renderer: plain memory copies only.
 */
#include "noirext.h"

SPSLOT *volatile spr_cur;          /* slot of the frame being drawn, 0 = capture off */
volatile u32 spr_bg_handle;        /* last full-screen picture drawn (credits screen) */

void spr_capture(const u8 *obj)
{
    SPSLOT *s = spr_cur;
    if ((*(const u32 *)obj & 0xBF) == 0x08 && *(const int *)(obj + 0x0C) == 640)
        spr_bg_handle = *(const u32 *)(obj + 0x14);
    if (!s)
        return;
    int lclip = *(const int *)(obj + 0x1C), tclip = *(const int *)(obj + 0x24);
    int bclip = *(const int *)(obj + 0x28);
    int w = *(const int *)(obj + 0x0C);
    int h = *(const int *)(obj + 0x10) + bclip;     /* DrawObject already took off botClip */
    int x = *(const s16 *)(obj + 0x2C) - lclip;     /* clipped position -> picture origin */
    int y = *(const s16 *)(obj + 0x2E) - tclip;
    u32 handle = *(const u32 *)(obj + 0x14);
    if (w <= 0 || h <= 0 || w > 640 || h > 480 || !handle)
        return;
    if (w == 640 && h >= 432 && (*(const u32 *)obj & 0xFF) == 0x08)
        return;                                     /* a background */
    /* the same picture is drawn once per dirty rectangle it touches */
    for (u32 i = s->n > 32 ? s->n - 32 : 0; i < s->n; i++)
        if (s->d[i].handle == handle && s->d[i].x == x && s->d[i].y == y)
            return;
    if (s->n >= SP_MAXD) {
        s->dropped++;
        return;
    }
    SPDRAW *d = &s->d[s->n++];
    d->x = (s16)x;
    d->y = (s16)y;
    d->w = (u16)w;
    d->h = (u16)h;
    d->handle = handle;
}

/* Entered by "call [type*4 + 0x47F5E4]" from DrawObject (object in ebp). */
#define SPR_STUB(name, target)                                              \
    ".globl _" name "\n_" name ":\n"                                         \
    "  pushfl\n  pushal\n  cld\n  pushl %ebp\n  call _spr_capture\n"         \
    "  addl $4, %esp\n  popal\n  popfl\n  pushl $" target "\n  ret\n"
__asm__(
    ".text\n"
    SPR_STUB("spr_hook_01", "0x4268C2")
    SPR_STUB("spr_hook_02", "0x415FA4")
    SPR_STUB("spr_hook_08", "0x423E18")
    SPR_STUB("spr_hook_41", "0x426919")
    SPR_STUB("spr_hook_42", "0x416008")
    SPR_STUB("spr_hook_48", "0x423E60"));
