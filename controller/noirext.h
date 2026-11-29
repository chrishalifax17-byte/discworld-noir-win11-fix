/* Shared helpers for the code linked into tin3_dxd.exe's .noirstk section. */
#ifndef NOIREXT_H
#define NOIREXT_H

typedef unsigned int   u32;
typedef unsigned short u16;
typedef short          s16;
typedef unsigned char  u8;

typedef void *(__stdcall *GetModuleHandleA_t)(const char *);
typedef void *(__stdcall *GetProcAddress_t)(void *, const char *);
typedef void *(__stdcall *LoadLibraryA_t)(const char *);

/* The only two functions taken from the game's import table; everything else
 * is resolved by name at runtime. */
#define pGetModuleHandleA (*(GetModuleHandleA_t *)0x5CA3D0)
#define pGetProcAddress   (*(GetProcAddress_t *)0x5CA3C4)

/* Game globals. */
#define GAME_HWND  (*(void *volatile *)0x5BDF90)
#define DEST_L     (*(volatile int *)0x5BDF7C)   /* picture rectangle, screen coords */
#define DEST_T     (*(volatile int *)0x5BDF80)
#define DEST_R     (*(volatile int *)0x5BDF84)
#define DEST_B     (*(volatile int *)0x5BDF88)

void *ext_proc(const char *dll, const char *name);   /* GetModuleHandle/LoadLibrary + GetProcAddress */
void gfx_poll(void);                                 /* main-thread housekeeping (hotkey) */

/* HD 3D characters: polygons captured from the game's 3D renderer (noir3d.c)
 * for one frame, redrawn by noirgfx.c's render thread. */
#define R3D_MAXP       3000         /* polygons per frame */
#define R3D_MAXMAT     4            /* models (texture sets) per frame */
#define R3D_SHADE_ROWS 22           /* shade table: 22 brightness rows x 256 colours */
typedef struct {
    u8 n, page, pad[2];             /* vertex count (3..8); page = model * 4 + texture page */
    float x[8], y[8], z[8], u[8], v[8];
    u8 s[8];                        /* shade row per vertex */
} R3POLY;
typedef struct {
    u32 npolys, nmats, dropped, foreign;
    u32 mat_base[R3D_MAXMAT];
    u8 page_ok[R3D_MAXMAT][4];
    u16 shade[R3D_MAXMAT][R3D_SHADE_ROWS * 256];
    u8 pages[R3D_MAXMAT * 4][65536];
    R3POLY polys[R3D_MAXP];
} R3SLOT;
extern R3SLOT *volatile r3d_cur;

/* HD text: letters drawn in one frame (noirtext.c). */
#define TX_MAXG   768               /* letter draws per frame */
#define TX_MAXDIM 128               /* largest letter bitmap handled */
#define TX_POOL   (TX_MAXG * 512)   /* 16-bit pixels per frame */
typedef struct {
    s16 x, y;                       /* letter origin in the 640x432 frame */
    u16 w, h;
    u32 src;                        /* game's bitmap pointer: identifies the letter */
    u32 off;                        /* first pixel in px[] */
    u16 base, colour;               /* pixels equal to base are drawn in colour */
} TXGLYPH;
typedef struct {
    u32 n, used, dropped;
    TXGLYPH g[TX_MAXG];
    u16 px[TX_POOL];
} TXSLOT;
extern TXSLOT *volatile txt_cur;

/* HD 2D art: pictures drawn in one frame (noirsprite.c). */
#define SP_MAXD 1024
typedef struct {
    s16 x, y;                       /* picture origin in the 640x432 frame */
    u16 w, h;
    u32 handle;                     /* image handle: remaster\sprites\hd\<handle>.png */
} SPDRAW;
typedef struct {
    u32 n, dropped;
    SPDRAW d[SP_MAXD];
} SPSLOT;
extern SPSLOT *volatile spr_cur;
extern volatile u32 spr_bg_handle;  /* last full-screen picture drawn */

#endif
