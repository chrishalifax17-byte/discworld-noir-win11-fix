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

#endif
