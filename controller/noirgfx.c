/*
 * noirgfx - GPU presentation with upscaling filters for Discworld Noir.
 *
 * The game renders every frame (gameplay, menus and movies) into a 640x432
 * DirectDraw back buffer and copies it to the window with one
 * IDirectDrawSurface::Blt at 0x44731a.  patch_noir.py redirects that call to
 * gfx_present(), which converts the back buffer to 32-bit BGRA and hands it to
 * a render thread.  The render thread owns an OpenGL context on the game
 * window and draws the frame into the aspect-correct picture rectangle with a
 * filter shader.  Rendering on our own thread keeps graphics-driver code off
 * the game's script coroutine stacks.
 *
 *   F11 cycles the filter: Sharp (Lanczos, default) -> Smooth (bicubic)
 *       -> Pixels (nearest) -> CRT.  The choice is saved in
 *       HKCU\SOFTWARE\Perfect Entertainment\Discworld Noir\Filter.
 *
 * If OpenGL cannot be set up, frames go through the original Blt.
 */
#include "noirext.h"

#define SRC_W 640
#define SRC_H 432
#define NUM_FILTERS 4

/* ---- Win32 / GL types ---- */
typedef struct { int left, top, right, bottom; } RECT32;
typedef struct { int x, y; } PT32;
typedef struct {
    u16 nSize, nVersion; u32 dwFlags; u8 iPixelType, cColorBits, cRedBits, cRedShift,
    cGreenBits, cGreenShift, cBlueBits, cBlueShift, cAlphaBits, cAlphaShift, cAccumBits,
    cAccumRedBits, cAccumGreenBits, cAccumBlueBits, cAccumAlphaBits, cDepthBits,
    cStencilBits, cAuxBuffers, iLayerType, bReserved; u32 dwLayerMask, dwVisibleMask,
    dwDamageMask;
} PFD;

/* DirectDraw surface description (DDSURFACEDESC, 108 bytes). */
typedef struct {
    u32 dwSize, dwFlags, dwHeight, dwWidth; int lPitch; u32 dwBackBufferCount,
    dwRefreshRate, dwAlphaBitDepth, dwReserved; void *lpSurface; u32 ck[8];
    u32 pfSize, pfFlags, pfFourCC, pfBits, pfR, pfG, pfB, pfA; u32 caps;
} DDSD;

typedef int (__stdcall *Blt_t)(void *, void *, void *, void *, u32, void *);
typedef int (__stdcall *Lock_t)(void *, void *, DDSD *, u32, void *);
typedef int (__stdcall *Unlock_t)(void *, void *);

#define WAPI(ret, name, ...) typedef ret (__stdcall *name##_t)(__VA_ARGS__); static name##_t p##name
WAPI(void *, CreateThread, void *, u32, u32 (__stdcall *)(void *), void *, u32, u32 *);
WAPI(void *, CreateEventA, void *, int, int, const char *);
WAPI(int, SetEvent, void *);
WAPI(u32, WaitForSingleObject, void *, u32);
WAPI(void *, VirtualAlloc, void *, u32, u32, u32);
WAPI(void *, GetDC, void *);
WAPI(int, GetClientRect, void *, RECT32 *);
WAPI(int, ClientToScreen, void *, PT32 *);
WAPI(short, GetAsyncKeyState, int);
WAPI(void *, GetForegroundWindow, void);
WAPI(u32, GetTickCount, void);
WAPI(void, Sleep, u32);
WAPI(int, PeekMessageA, void *, void *, u32, u32, u32);
WAPI(int, ChoosePixelFormat, void *, const PFD *);
WAPI(int, SetPixelFormat, void *, int, const PFD *);
WAPI(int, SwapBuffers, void *);
WAPI(void *, wglCreateContext, void *);
WAPI(int, wglMakeCurrent, void *, void *);
WAPI(void *, wglGetProcAddress, const char *);
WAPI(int, RegCreateKeyExA, void *, const char *, u32, void *, u32, u32, void *, void **, u32 *);
WAPI(int, RegQueryValueExA, void *, const char *, u32 *, u32 *, void *, u32 *);
WAPI(int, RegSetValueExA, void *, const char *, u32, u32, const void *, u32);
WAPI(int, RegCloseKey, void *);
WAPI(void, glClearColor, float, float, float, float);
WAPI(void, glClear, u32);
WAPI(void, glViewport, int, int, int, int);
WAPI(void, glGenTextures, int, u32 *);
WAPI(void, glBindTexture, u32, u32);
WAPI(void, glTexParameteri, u32, u32, int);
WAPI(void, glTexImage2D, u32, int, int, int, int, int, u32, u32, const void *);
WAPI(void, glTexSubImage2D, u32, int, int, int, int, int, u32, u32, const void *);
WAPI(void, glPixelStorei, u32, int);
WAPI(void, glBegin, u32);
WAPI(void, glEnd, void);
WAPI(void, glTexCoord2f, float, float);
WAPI(void, glVertex2f, float, float);
WAPI(void, glEnable, u32);
WAPI(void, glDisable, u32);
WAPI(void, glDepthFunc, u32);
WAPI(void, glTexCoord4f, float, float, float, float);
WAPI(void, glVertex4f, float, float, float, float);
WAPI(void, glBlendFunc, u32, u32);
/* GL 2.0 (via wglGetProcAddress) */
WAPI(u32, glCreateShader, u32);
WAPI(void, glShaderSource, u32, int, const char *const *, const int *);
WAPI(void, glCompileShader, u32);
WAPI(void, glGetShaderiv, u32, u32, int *);
WAPI(u32, glCreateProgram, void);
WAPI(void, glAttachShader, u32, u32);
WAPI(void, glLinkProgram, u32);
WAPI(void, glGetProgramiv, u32, u32, int *);
WAPI(void, glUseProgram, u32);
WAPI(int, glGetUniformLocation, u32, const char *);
WAPI(void, glUniform1i, int, int);
WAPI(void, glUniform2f, int, float, float);
WAPI(int, wglSwapIntervalEXT, int);
WAPI(void, glActiveTexture, u32);
/* HD 3D characters: framebuffer objects (GL 3.0 / ARB_framebuffer_object) */
WAPI(void, glGenFramebuffers, int, u32 *);
WAPI(void, glBindFramebuffer, u32, u32);
WAPI(void, glFramebufferTexture2D, u32, u32, u32, u32, int);
WAPI(void, glGenRenderbuffers, int, u32 *);
WAPI(void, glBindRenderbuffer, u32, u32);
WAPI(void, glRenderbufferStorage, u32, u32, int, int);
WAPI(void, glFramebufferRenderbuffer, u32, u32, u32, u32);
WAPI(u32, glCheckFramebufferStatus, u32);
WAPI(void, glMultiTexCoord2f, u32, float, float);
WAPI(void, glMultiTexCoord4f, u32, float, float, float, float);
WAPI(void, glUniform1f, int, float);
WAPI(void, glUniform1fv, int, int, const float *);
WAPI(void, glUniform3fv, int, int, const float *);
/* HD backgrounds: file access and GDI+ PNG decoding */
WAPI(void *, CreateFileA, const char *, u32, u32, void *, u32, u32, void *);
WAPI(int, ReadFile, void *, void *, u32, u32 *, void *);
WAPI(u32, GetFileSize, void *, u32 *);
WAPI(int, CloseHandle, void *);
typedef struct { u32 version; void *debug_cb; int no_bg_thread, no_codecs; } GDIPIN;
typedef struct { u32 width, height; int stride; u32 format; void *scan0; u32 reserved; } GDIPDATA;
typedef struct { int x, y, w, h; } GDIPRECT;
WAPI(int, GdiplusStartup, u32 *, const GDIPIN *, void *);
WAPI(int, GdipCreateBitmapFromFile, const u16 *, void **);
WAPI(int, GdipGetImageWidth, void *, u32 *);
WAPI(int, GdipGetImageHeight, void *, u32 *);
WAPI(int, GdipBitmapLockBits, void *, const GDIPRECT *, u32, u32, GDIPDATA *);
WAPI(int, GdipBitmapUnlockBits, void *, GDIPDATA *);
WAPI(int, GdipDisposeImage, void *);

#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_NEAREST 0x2600
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_RGBA8 0x8058
#define GL_BGRA 0x80E1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_QUADS 0x0007
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82

/* ---- shared state (in .bss, zero-filled) ---- */
static volatile int g_state;        /* 0 = not started, 1 = starting, 2 = ready, -1 = failed */
static volatile int g_mode;         /* filter index */
static volatile u32 g_shared;       /* triple-buffer slot index | NEW flag */
static u32 g_prod, g_cons;          /* producer / consumer slot indices */
static u32 *g_buf[3];
static u32 *g_lut;                  /* 16-bit -> BGRA lookup */
static u32 g_lut_fmt;               /* masks hash the LUT was built for */
static void *g_event;
static void *g_hkey;
static int g_prev_f11, g_prev_f12;
static volatile int g_hd_on = 1;    /* HD backgrounds enabled (F12) */
static volatile int g_r3d_on = 1;   /* HD 3D characters enabled (Shift+F12) */
static volatile int g_r3d_ok;       /* render thread has set up the 3D redraw */
static R3SLOT *g_r3slot[3];         /* polygon capture, one per frame slot */
static volatile int g_txt_on = 1;   /* HD text enabled (Shift+F11) */
static volatile int g_txt_ok;       /* render thread has set up HD text */
static volatile int g_glow_on = 1;  /* light glow and rays (F9) */
static int g_prev_f9;
static volatile int g_credits;      /* the frame is the credits screen */
static TXSLOT *g_txslot[3];         /* letter capture, one per frame slot */

#define NEWFLAG 4u

static int resolve_all(void)
{
#define R(dll, f) if (!(p##f = (f##_t)ext_proc(dll, #f))) return 0
    R("kernel32.dll", CreateThread); R("kernel32.dll", CreateEventA);
    R("kernel32.dll", SetEvent); R("kernel32.dll", WaitForSingleObject);
    R("kernel32.dll", VirtualAlloc);
    R("user32.dll", GetDC); R("user32.dll", GetClientRect); R("user32.dll", ClientToScreen);
    R("user32.dll", GetAsyncKeyState); R("user32.dll", GetForegroundWindow);
    R("user32.dll", PeekMessageA); R("kernel32.dll", GetTickCount); R("kernel32.dll", Sleep);
    R("gdi32.dll", ChoosePixelFormat); R("gdi32.dll", SetPixelFormat); R("gdi32.dll", SwapBuffers);
    R("advapi32.dll", RegCreateKeyExA); R("advapi32.dll", RegQueryValueExA);
    R("advapi32.dll", RegSetValueExA); R("advapi32.dll", RegCloseKey);
    R("opengl32.dll", wglCreateContext); R("opengl32.dll", wglMakeCurrent);
    R("opengl32.dll", wglGetProcAddress);
    R("opengl32.dll", glClearColor); R("opengl32.dll", glClear); R("opengl32.dll", glViewport);
    R("opengl32.dll", glGenTextures); R("opengl32.dll", glBindTexture);
    R("opengl32.dll", glTexParameteri); R("opengl32.dll", glTexImage2D);
    R("opengl32.dll", glTexSubImage2D); R("opengl32.dll", glPixelStorei);
    R("opengl32.dll", glBegin); R("opengl32.dll", glEnd); R("opengl32.dll", glTexCoord2f);
    R("opengl32.dll", glVertex2f); R("opengl32.dll", glEnable);
    R("opengl32.dll", glDisable); R("opengl32.dll", glDepthFunc);
    R("opengl32.dll", glTexCoord4f); R("opengl32.dll", glVertex4f);
    R("opengl32.dll", glBlendFunc);
#undef R
    return 1;
}

static int resolve_gl2(void)
{
#define G(f) if (!(p##f = (f##_t)pwglGetProcAddress(#f))) return 0
    G(glCreateShader); G(glShaderSource); G(glCompileShader); G(glGetShaderiv);
    G(glCreateProgram); G(glAttachShader); G(glLinkProgram); G(glGetProgramiv);
    G(glUseProgram); G(glGetUniformLocation); G(glUniform1i); G(glUniform2f);
#undef G
    pwglSwapIntervalEXT = (wglSwapIntervalEXT_t)pwglGetProcAddress("wglSwapIntervalEXT");
    pglActiveTexture = (glActiveTexture_t)pwglGetProcAddress("glActiveTexture");
    return 1;
}

/* Optional: everything the HD background compositor needs. */
static int resolve_hd(void)
{
#define R(dll, f) if (!(p##f = (f##_t)ext_proc(dll, #f))) return 0
    R("kernel32.dll", CreateFileA); R("kernel32.dll", ReadFile);
    R("kernel32.dll", GetFileSize); R("kernel32.dll", CloseHandle);
    R("gdiplus.dll", GdiplusStartup); R("gdiplus.dll", GdipCreateBitmapFromFile);
    R("gdiplus.dll", GdipGetImageWidth); R("gdiplus.dll", GdipGetImageHeight);
    R("gdiplus.dll", GdipBitmapLockBits); R("gdiplus.dll", GdipBitmapUnlockBits);
    R("gdiplus.dll", GdipDisposeImage);
#undef R
    return pglActiveTexture != 0;
}

/* ---- settings ---- */
static void settings_open(void)
{
    u32 disp;
    if (pRegCreateKeyExA((void *)0x80000001, "SOFTWARE\\Perfect Entertainment\\Discworld Noir",
                         0, 0, 0, 0xF003F, 0, &g_hkey, &disp) != 0)
        g_hkey = 0;
    if (g_hkey) {
        u32 v = 0, type = 0, size = 4;
        if (pRegQueryValueExA(g_hkey, "Filter", 0, &type, &v, &size) == 0 && type == 4 &&
            v < NUM_FILTERS)
            g_mode = (int)v;
        size = 4;
        if (pRegQueryValueExA(g_hkey, "HDBackgrounds", 0, &type, &v, &size) == 0 && type == 4)
            g_hd_on = v != 0;
        size = 4;
        if (pRegQueryValueExA(g_hkey, "HD3D", 0, &type, &v, &size) == 0 && type == 4)
            g_r3d_on = v != 0;
        size = 4;
        if (pRegQueryValueExA(g_hkey, "HDText", 0, &type, &v, &size) == 0 && type == 4)
            g_txt_on = v != 0;
        size = 4;
        if (pRegQueryValueExA(g_hkey, "Glow", 0, &type, &v, &size) == 0 && type == 4)
            g_glow_on = v != 0;
    }
}

static void settings_save(void)
{
    u32 v = (u32)g_mode, hd = g_hd_on ? 1 : 0, r3 = g_r3d_on ? 1 : 0, tx = g_txt_on ? 1 : 0, gl = g_glow_on ? 1 : 0;
    if (g_hkey) {
        pRegSetValueExA(g_hkey, "Filter", 0, 4 /* REG_DWORD */, &v, 4);
        pRegSetValueExA(g_hkey, "HDBackgrounds", 0, 4, &hd, 4);
        pRegSetValueExA(g_hkey, "HD3D", 0, 4, &r3, 4);
        pRegSetValueExA(g_hkey, "HDText", 0, 4, &tx, 4);
        pRegSetValueExA(g_hkey, "Glow", 0, 4, &gl, 4);
    }
}


/* ---- "Graphics" page in the game's F1 menu ----
 * The game's menus are tables of 40-byte boxes (type, function, text method,
 * text, x, y, w, h, value pointer, image) behind a 24-byte header (x, y, extra
 * window, boxes, count, heading).  patch_noir.py turns the unused debug entry of
 * the six-button main menu into "Graphics" (its function opens menu 6) and points
 * menu 6 at g_menu_gfx below.  Tick boxes flip *value themselves; gfx_poll
 * notices and saves.  Labels use string numbers >= 100, which the hooks on
 * SysString (0x45E628) and LoadStringRes (0x45E4E8) turn into our own text. */
typedef struct { int type, func, tm, text, x, y, w, h; volatile int *val; int image; } MENUBOX;
typedef struct { int x, y, extra; MENUBOX *box; int n, heading; } MENUINIT;

static int g_menu_smooth = 1;        /* slider: 0 Pixel, 1 Sharp, 2 Smooth */
static int g_menu_crt;               /* tick box: CRT look */
static const char *const g_menu_str[] = {
    "Graphics", "Picture Smoothing", "HD Artwork", "HD Characters", "HD Text",
    "Light Glow", "CRT Look",
};
const char menu_gfx_label[] = "Graphics";

static MENUBOX g_menu_boxes[] = {
    { 4, 0, 1, 101, 280, 60, 2, 1, &g_menu_smooth, 0 },
    { 7, 0, 1, 102, 76, 135, 49, 45, &g_hd_on, 0 },
    { 7, 0, 1, 103, 256, 135, 49, 45, &g_r3d_on, 0 },
    { 7, 0, 1, 104, 436, 135, 49, 45, &g_txt_on, 0 },
    { 7, 0, 1, 105, 166, 228, 49, 45, &g_glow_on, 0 },
    { 7, 0, 1, 106, 346, 228, 49, 45, &g_menu_crt, 0 },
};
MENUINIT menu_gfx = { 40, 16, 0, g_menu_boxes, 6, 100 };

/* LoadStringRes(id, buf, len) for our ids; returns the length. */
int menu_string(u32 id, char *buf, int len)
{
    u32 i = id - 0x7FFF0000u - 100;
    const char *s = i < sizeof g_menu_str / sizeof g_menu_str[0] ? g_menu_str[i] : "";
    int n = 0;
    while (s[n] && n < len - 1) {
        buf[n] = s[n];
        n++;
    }
    if (len > 0)
        buf[n] = 0;
    return n;
}

__asm__(
    ".text\n"
    ".globl _menu_sysstr_hook\n"
    "_menu_sysstr_hook:\n"             /* SysString(eax = index) */
    "  cmpl $100, %eax\n  jl 1f\n"
    "  addl $0x7FFF0000, %eax\n  ret\n"
    "1:\n  pushl %ebp\n  movl %esp, %ebp\n  pushl %edi\n  pushl %ebx\n"
    "  pushl $0x45E62D\n  ret\n"
    ".globl _menu_loadstr_hook\n"
    "_menu_loadstr_hook:\n"            /* LoadStringRes(eax = id, edx = buf, ecx = len) */
    "  cmpl $0x7FFF0064, %eax\n  jb 2f\n  cmpl $0x7FFF00C8, %eax\n  jae 2f\n"
    "  pushl %ecx\n  pushl %edx\n  pushl %eax\n  call _menu_string\n  addl $12, %esp\n  ret\n"
    "2:\n  pushl %ebp\n  movl %esp, %ebp\n  pushl %edi\n  pushl %edi\n"
    "  pushl $0x45E4ED\n  ret\n");

static const int g_smooth_mode[3] = { 2, 0, 1 };   /* slider -> filter */

static void menu_from_mode(void)
{
    if (g_mode == 3) {
        g_menu_crt = 1;
    } else {
        g_menu_crt = 0;
        g_menu_smooth = g_mode == 2 ? 0 : g_mode == 0 ? 1 : 2;
    }
}

/* Main thread: apply and save what the menu (or a hotkey) changed. */
static void menu_poll(void)
{
    static int init, l_smooth, l_crt, l_mode, l_hd, l_r3d, l_txt, l_glow;
    if (!init) {
        menu_from_mode();
        init = 1;
        l_smooth = g_menu_smooth; l_crt = g_menu_crt; l_mode = g_mode;
        l_hd = g_hd_on; l_r3d = g_r3d_on; l_txt = g_txt_on; l_glow = g_glow_on;
        return;
    }
    if (g_menu_smooth < 0) g_menu_smooth = 0;
    if (g_menu_smooth > 2) g_menu_smooth = 2;
    if (g_menu_smooth != l_smooth || g_menu_crt != l_crt)
        g_mode = g_menu_crt ? 3 : g_smooth_mode[g_menu_smooth];
    else if (g_mode != l_mode)
        menu_from_mode();                          /* F11 */
    if (g_mode != l_mode || g_hd_on != l_hd || g_r3d_on != l_r3d || g_txt_on != l_txt ||
        g_glow_on != l_glow) {
        settings_save();
        pSetEvent(g_event);
    }
    l_smooth = g_menu_smooth; l_crt = g_menu_crt; l_mode = g_mode;
    l_hd = g_hd_on; l_r3d = g_r3d_on; l_txt = g_txt_on; l_glow = g_glow_on;
}

/* ---- shaders ---- */
static const char vs_src[] =
    "#version 110\n"
    "varying vec2 uv;\n"
    "void main() { uv = gl_MultiTexCoord0.xy; gl_Position = gl_Vertex; }\n";

static const char fs_src[] =
    "#version 110\n"
    "uniform sampler2D tex;\n"
    "uniform sampler2D lowTex;\n"     /* original background (match reference) */
    "uniform sampler2D hiTex;\n"      /* AI-upscaled background */
    "uniform vec2 srcSize;\n"
    "uniform vec2 outSize;\n"
    "uniform int mode;\n"
    "uniform int useBg;\n"
    "uniform sampler2D visTex;\n"     /* HD 3D: r = show HD character, g = game pixel is character */
    "uniform sampler2D hiChar;\n"     /* HD 3D: characters redrawn at output resolution */
    "uniform int use3d;\n"
    "uniform sampler2D txtMask;\n"    /* HD text: game texels showing a letter */
    "uniform int useTxt;\n"
    "varying vec2 uv;\n"
    "vec3 texel(vec2 p) {\n"
    "  p = clamp(p, vec2(0.0), srcSize - 1.0);\n"
    "  return texture2D(tex, (p + 0.5) / srcSize).rgb;\n"
    "}\n"
    "float bgMatch(vec2 p) {\n"
    "  p = clamp(p, vec2(0.0), srcSize - 1.0);\n"
    "  vec3 d = abs(texel(p) - texture2D(lowTex, (p + 0.5) / srcSize).rgb);\n"
    "  return max(d.r, max(d.g, d.b)) < 0.02 ? 1.0 : 0.0;\n"
    "}\n"
    "float bgMask(vec2 pos) {\n"     /* bilinear blend of per-texel matches: soft edges */
    "  vec2 b = floor(pos), f = pos - b;\n"
    "  return mix(mix(bgMatch(b), bgMatch(b + vec2(1.0, 0.0)), f.x),\n"
    "             mix(bgMatch(b + vec2(0.0, 1.0)), bgMatch(b + vec2(1.0, 1.0)), f.x), f.y);\n"
    "}\n"
    "float lanczos2(float x) {\n"
    "  x = abs(x);\n"
    "  if (x < 1e-4) return 1.0;\n"
    "  if (x >= 2.0) return 0.0;\n"
    "  float a = 3.14159265 * x;\n"
    "  return 2.0 * sin(a) * sin(a * 0.5) / (a * a);\n"
    "}\n"
    "float mitchell(float x) {\n"
    "  x = abs(x);\n"
    "  float B = 1.0 / 3.0, C = 1.0 / 3.0;\n"
    "  if (x < 1.0) return ((12.0 - 9.0*B - 6.0*C)*x*x*x + (-18.0 + 12.0*B + 6.0*C)*x*x + (6.0 - 2.0*B)) / 6.0;\n"
    "  if (x < 2.0) return ((-B - 6.0*C)*x*x*x + (6.0*B + 30.0*C)*x*x + (-12.0*B - 48.0*C)*x + (8.0*B + 24.0*C)) / 6.0;\n"
    "  return 0.0;\n"
    "}\n"
    "vec3 sample4x4(vec2 pos, bool lz) {\n"
    "  vec2 base = floor(pos);\n"
    "  vec2 f = pos - base;\n"
    "  vec3 sum = vec3(0.0); float wsum = 0.0;\n"
    "  vec3 mn = vec3(1.0), mx = vec3(0.0);\n"
    "  for (float j = -1.0; j <= 2.0; j += 1.0) {\n"
    "    float wy = lz ? lanczos2(j - f.y) : mitchell(j - f.y);\n"
    "    for (float i = -1.0; i <= 2.0; i += 1.0) {\n"
    "      float w = wy * (lz ? lanczos2(i - f.x) : mitchell(i - f.x));\n"
    "      vec3 c = texel(base + vec2(i, j));\n"
    "      sum += c * w; wsum += w;\n"
    "      if (i >= 0.0 && i <= 1.0 && j >= 0.0 && j <= 1.0) { mn = min(mn, c); mx = max(mx, c); }\n"
    "    }\n"
    "  }\n"
    "  vec3 c = sum / wsum;\n"
    "  return lz ? clamp(c, mn, mx) : c;\n"   /* anti-ringing for Lanczos */
    "}\n"
    "void main() {\n"
    "  vec2 pos = uv * srcSize - 0.5;\n"
    "  vec3 col;\n"
    "  if (mode == 2) {\n"
    "    col = texel(floor(uv * srcSize));\n"
    "  } else if (mode == 1) {\n"
    "    col = sample4x4(pos, false);\n"
    "  } else {\n"
    "    col = sample4x4(pos, true);\n"
    "  }\n"
    "  if (useBg != 0 && mode != 2) {\n"
    "    float m = bgMask(pos);\n"
    "    if (mode == 0 && m < 1.0) {\n"   /* sharpen characters/overlays to suit HD backgrounds */
    "      vec3 soft = sample4x4(pos, false);\n"
    "      vec3 sh = clamp(col + 0.9 * (col - soft), 0.0, 1.0);\n"
    "      col = mix(col, sh, 1.0 - m);\n"
    "    }\n"
    "    if (m > 0.0) col = mix(col, texture2D(hiTex, uv).rgb, m);\n"
    "  }\n"
    "  if (useTxt != 0 && useBg != 0)\n"      /* hide the low-res letters under the HD ones */
    "    col = mix(col, texture2D(hiTex, uv).rgb, texture2D(txtMask, uv).r);\n"
    "  if (use3d != 0) {\n"
    "    vec4 vis = texture2D(visTex, uv);\n"
    "    vec4 hc = texture2D(hiChar, uv);\n"     /* premultiplied colour, alpha = coverage */
    "    if (mode != 1) {\n"                     /* unsharp mask inside the character (not Smooth) */
    "      vec2 o = 1.0 / outSize;\n"
    "      vec4 n = 0.25 * (texture2D(hiChar, uv + vec2(o.x, 0.0)) + texture2D(hiChar, uv - vec2(o.x, 0.0))\n"
    "                     + texture2D(hiChar, uv + vec2(0.0, o.y)) + texture2D(hiChar, uv - vec2(0.0, o.y)));\n"
    "      float inner = smoothstep(0.9, 1.0, min(hc.a, n.a));\n"   /* not at the outline: no halos */
    "      hc.rgb = clamp(hc.rgb + 0.6 * inner * (hc.rgb - n.rgb), 0.0, 1.0);\n"
    "    }\n"
    "    if (useBg != 0)\n"                      /* game's silhouette outside the HD one */
    "      col = mix(col, texture2D(hiTex, uv).rgb, clamp(vis.g * (1.0 - hc.a), 0.0, 1.0));\n"
    "    col = col * (1.0 - vis.r * hc.a) + vis.r * hc.rgb;\n"
    "  }\n"
    "  {\n"
    "    if (mode == 3) {\n"
    "      float y = uv.y * srcSize.y;\n"
    "      float d = fract(y) - 0.5;\n"
    "      float beam = exp(-d * d * 10.0);\n"
    "      col *= mix(0.55, 1.25, beam);\n"
    "      float m = mod(floor(gl_FragCoord.x), 3.0);\n"
    "      vec3 mask = m < 1.0 ? vec3(1.08, 0.94, 0.94) : (m < 2.0 ? vec3(0.94, 1.08, 0.94) : vec3(0.94, 0.94, 1.08));\n"
    "      col *= mask;\n"
    "      vec2 v = uv - 0.5;\n"
    "      col *= 1.0 - dot(v, v) * 0.35;\n"
    "    }\n"
    "  }\n"
    "  gl_FragColor = vec4(col, 1.0);\n"
    "}\n";

static u32 compile(u32 type, const char *src)
{
    u32 s = pglCreateShader(type);
    int ok = 0;
    pglShaderSource(s, 1, &src, 0);
    pglCompileShader(s);
    pglGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    return ok ? s : 0;
}

/* ---- render thread ---- */
static void *g_dc;
static u32 g_prog, g_tex, g_tex_low, g_tex_hi;
static int u_mode, u_src, u_out, u_usebg, u_use3d, u_usetxt;

/* ---- HD backgrounds ---- */
#define GL_TEXTURE0 0x84C0
#define GL_LINEAR 0x2601
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#define GL_GENERATE_MIPMAP 0x8191
#define SIG_N 256

typedef struct { char name[32]; u32 sig[SIG_N]; } BGENTRY;
static BGENTRY *g_bgs;
static u32 g_nbgs;
static int g_hd_ready;              /* index + GDI+ + textures available */
static int g_bg_cur = -1;           /* background currently loaded into the textures */
static int g_bg_ok;                 /* g_bg_cur loaded successfully */
static int g_hd_stage;              /* diagnostics: 0 none, 1 resolved, 2 index ok, 3 gdi+ ok */
static void hd_status(void);

/* The game changes its current directory (e.g. to the CD while checking it),
 * so build absolute paths from its install path ("HD Path", read at startup). */
#define GAME_HD_PATH ((const char *)0x5B9D4C)
static void game_path(char *out, int cap, const char *a, const char *b, const char *c)
{
    const char *parts[5] = { GAME_HD_PATH, "\\", a, b, c };
    int n = 0;
    for (int i = 0; i < 5; i++)
        for (const char *s = parts[i]; s && *s && n < cap - 1; s++)
            out[n++] = *s;
    out[n] = 0;
}

static int sig_x(int i) { return 20 + 40 * (i & 15); }
static int sig_y(int i) { return 13 + 27 * (i >> 4); }

static void *read_whole(const char *path, u32 *len)
{
    void *h = pCreateFileA(path, 0x80000000 /* GENERIC_READ */, 1, 0, 3 /* OPEN_EXISTING */, 0, 0);
    if (h == (void *)-1)
        return 0;
    u32 size = pGetFileSize(h, 0), got = 0;
    void *buf = size ? pVirtualAlloc(0, size, 0x3000, 4) : 0;
    if (buf && (!pReadFile(h, buf, size, &got, 0) || got != size))
        buf = 0;
    pCloseHandle(h);
    *len = size;
    return buf;
}

/* ---- HD cutscenes: every movie frame has an entry like a background ---- */
#define MOVIE_ITEM 0x10000          /* item ids >= this are movie frames */
#define MHASH_SIZE 65536
static BGENTRY *g_movs;
static u32 g_nmovs;
static u16 *g_mhash;                /* open addressing: movie index + 1, 0 = empty */
static int g_mov_last = -1;         /* last matched movie frame */

static u32 movie_hash(const u32 *v, int stride_is_frame)
{
    /* FNV-1a over 16 sample points (sig indices 0, 17, 34, ... 255) */
    u32 h = 2166136261u;
    for (int k = 0; k < 16; k++) {
        int i = k * 17;
        u32 x = stride_is_frame ? v[sig_y(i) * SRC_W + sig_x(i)] : v[i];
        h = (h ^ x) * 16777619u;
    }
    return h;
}

static void movies_init(void)
{
    u32 len;
    char ipath[300];
    game_path(ipath, sizeof ipath, "remaster\\movies.bin", 0, 0);
    const u8 *idx = (const u8 *)read_whole(ipath, &len);
    if (!idx || len < 8 || idx[0] != 'N' || idx[1] != 'M' || idx[2] != 'V' || idx[3] != '1' ||
        len < 8 + *(const u32 *)(idx + 4) * sizeof(BGENTRY) || *(const u32 *)(idx + 4) > 60000)
        return;
    g_mhash = (u16 *)pVirtualAlloc(0, MHASH_SIZE * 2, 0x3000, 4);
    if (!g_mhash)
        return;
    g_movs = (BGENTRY *)(idx + 8);
    g_nmovs = *(const u32 *)(idx + 4);
    for (u32 m = 0; m < g_nmovs; m++) {
        u32 slot = movie_hash(g_movs[m].sig, 0) & (MHASH_SIZE - 1);
        while (g_mhash[slot])
            slot = (slot + 1) & (MHASH_SIZE - 1);
        g_mhash[slot] = (u16)(m + 1);
    }
}

static int movie_score(const u32 *frame, int m)
{
    const u32 *s = g_movs[m].sig;
    int score = 0;
    for (int i = 0; i < SIG_N; i++)
        score += frame[sig_y(i) * SRC_W + sig_x(i)] == s[i];
    return score;
}

/* Which cutscene frame is on screen, if any?  Subtitles may cover a few sample
 * points, so a frame needs 200 of 256 to match.  Try the frames right after the
 * last match first, then the hash table, then (while a movie is playing) the
 * neighbourhood of the last match. */
static int identify_movie(const u32 *frame)
{
    if (!g_nmovs)
        return -1;
    if (g_mov_last >= 0) {
        for (int d = 1; d <= 3; d++) {
            int m = g_mov_last + d;
            if (m < (int)g_nmovs && movie_score(frame, m) >= 200)
                return g_mov_last = m;
        }
        if (movie_score(frame, g_mov_last) >= 200)
            return g_mov_last;
    }
    u32 slot = movie_hash(frame, 1) & (MHASH_SIZE - 1);
    for (int probes = 0; g_mhash[slot] && probes < 64; probes++) {
        int m = g_mhash[slot] - 1;
        if (movie_score(frame, m) >= 200)
            return g_mov_last = m;
        slot = (slot + 1) & (MHASH_SIZE - 1);
    }
    if (g_mov_last >= 0) {
        int lo = g_mov_last - 48, hi = g_mov_last + 48;
        if (lo < 0) lo = 0;
        if (hi > (int)g_nmovs - 1) hi = (int)g_nmovs - 1;
        for (int m = lo; m <= hi; m++)
            if (movie_score(frame, m) >= 200)
                return g_mov_last = m;
        g_mov_last = -1;
    }
    return -1;
}

static void hd_init(void)
{
    u32 len;
    if (!resolve_hd()) {
        hd_status();
        return;
    }
    g_hd_stage = 1;
    char ipath[300];
    game_path(ipath, sizeof ipath, "remaster\\index.bin", 0, 0);
    const u8 *idx = (const u8 *)read_whole(ipath, &len);
    if (!idx || len < 8 || idx[0] != 'N' || idx[1] != 'B' || idx[2] != 'G' || idx[3] != '1' ||
        len < 8 + *(const u32 *)(idx + 4) * sizeof(BGENTRY)) {
        hd_status();
        return;
    }
    g_nbgs = *(const u32 *)(idx + 4);
    g_bgs = (BGENTRY *)(idx + 8);
    g_hd_stage = 2;
    u32 token;
    GDIPIN in = { 1, 0, 0, 0 };
    if (pGdiplusStartup(&token, &in, 0) != 0) {
        hd_status();
        return;
    }
    g_hd_stage = 3;
    pglGenTextures(1, &g_tex_low);
    pglGenTextures(1, &g_tex_hi);
    g_hd_ready = 1;
    movies_init();
    hd_status();
}

/* Diagnostics: HKCU\...\Discworld Noir\HDStatus (REG_SZ). */
static int g_last_best = -1, g_last_score;
static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *put_i(char *p, int v)
{
    char t[12]; int n = 0;
    if (v < 0) { *p++ = '-'; v = -v; }
    do { t[n++] = '0' + v % 10; v /= 10; } while (v);
    while (n) *p++ = t[--n];
    return p;
}
static void hd_status(void)
{
    char s[160], *p = s;
    p = put_s(p, "stage="); p = put_i(p, g_hd_stage);
    p = put_s(p, " bgs="); p = put_i(p, (int)g_nbgs);
    p = put_s(p, " movies="); p = put_i(p, (int)g_nmovs);
    p = put_s(p, " best="); p = put_s(p, g_last_best >= 0 ? g_bgs[g_last_best].name : "-");
    p = put_s(p, " score="); p = put_i(p, g_last_score);
    p = put_s(p, " loaded="); p = put_i(p, g_bg_ok);
    *p++ = 0;
    if (g_hkey)
        pRegSetValueExA(g_hkey, "HDStatus", 0, 1 /* REG_SZ */, s, (u32)(p - s));
}

/* Which background is on screen?  Exact comparison of the 256 sample points;
 * characters and text cover some of them, so the best match only needs ~30%. */
static int identify(const u32 *frame)
{
    int best = -1, best_score = 0, cur_score = 0;
    for (u32 b = 0; b < g_nbgs; b++) {
        const u32 *s = g_bgs[b].sig;
        int score = 0;
        for (int i = 0; i < SIG_N; i++)
            score += frame[sig_y(i) * SRC_W + sig_x(i)] == s[i];
        if (score > best_score) { best_score = score; best = (int)b; }
        if ((int)b == g_bg_cur) cur_score = score;
    }
    if (best != g_last_best || best_score / 16 != g_last_score / 16) {
        g_last_best = best;
        g_last_score = best_score;
        hd_status();
    }
    if (best_score < 80)
        return -1;
    if (g_bg_cur >= 0 && g_bg_cur < MOVIE_ITEM && best != g_bg_cur && cur_score >= 80 &&
        best_score < cur_score + 32)
        return g_bg_cur;                     /* hysteresis: keep the current one */
    return best;
}

/* Decode a PNG with GDI+ and upload it to texture unit `unit`. */
static int load_png(const char *path, u32 tex, int unit, int mip)
{
    u16 wpath[260];
    int i = 0;
    for (; path[i] && i < 259; i++)
        wpath[i] = (u8)path[i];
    wpath[i] = 0;
    void *bmp = 0;
    if (pGdipCreateBitmapFromFile(wpath, &bmp) != 0 || !bmp)
        return 0;
    u32 w = 0, h = 0;
    pGdipGetImageWidth(bmp, &w);
    pGdipGetImageHeight(bmp, &h);
    GDIPRECT r = { 0, 0, (int)w, (int)h };
    GDIPDATA d;
    int ok = 0;
    if (pGdipBitmapLockBits(bmp, &r, 1 /* read */, 0x26200A /* 32bppARGB */, &d) == 0) {
        pglActiveTexture(GL_TEXTURE0 + unit);
        pglBindTexture(GL_TEXTURE_2D, tex);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mip ? GL_LINEAR : GL_NEAREST);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mip ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
        pglTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, mip ? 1 : 0);
        pglPixelStorei(0x0CF2 /* GL_UNPACK_ROW_LENGTH */, d.stride / 4);
        pglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (int)w, (int)h, 0, GL_BGRA, GL_UNSIGNED_BYTE, d.scan0);
        pglPixelStorei(0x0CF2, 0);
        pGdipBitmapUnlockBits(bmp, &d);
        ok = 1;
    }
    pGdipDisposeImage(bmp);
    pglActiveTexture(GL_TEXTURE0);
    pglBindTexture(GL_TEXTURE_2D, g_tex);
    return ok;
}

static void select_bg(int b)
{
    if (b == g_bg_cur)
        return;
    g_bg_cur = b;
    g_bg_ok = 0;
    if (b < 0)
        return;
    char path[300], name[40];
    int movie = b >= MOVIE_ITEM;
    const char *dirs[2] = { movie ? "remaster\\movies\\sd\\" : "remaster\\sd\\",
                            movie ? "remaster\\movies\\hd\\" : "remaster\\hd\\" };
    const char *exts[2] = { ".png", movie ? ".jpg" : ".png" };
    const BGENTRY *e = movie ? &g_movs[b - MOVIE_ITEM] : &g_bgs[b];
    int ok = 1, n = 0;
    for (const char *s = e->name; *s && n < 31; s++) name[n++] = *s;
    name[n] = 0;
    for (int k = 0; k < 2 && ok; k++) {
        game_path(path, sizeof path, dirs[k], name, exts[k]);
        ok = load_png(path, k ? g_tex_hi : g_tex_low, k ? 2 : 1, k);
    }
    g_bg_ok = ok;
    hd_status();
}

/* ---- HD 3D characters ----
 * noir3d.c records every textured polygon the game's 3D renderer draws (screen
 * x/y in the 640x432 frame, view depth, texel u/v, shade row) together with the
 * model's 8-bit texture pages and the 22-row shade table.  Each frame:
 *   pass 1 (lo)  redraws them at 640x432 exactly as the game does (affine,
 *                nearest texel, stepped shading) with a depth buffer;
 *   pass 2 (vis) compares that with the game's own frame, texel by texel: where
 *                the game shows something else (scenery in front, text, cursor)
 *                the HD character must not be drawn;
 *   pass 3 (hi)  redraws them at 2x the output resolution, perspective-correct,
 *                with filtered textures and smooth shading;
 * and the final composite puts pass 3 over the picture where pass 2 allows. */
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_DEPTH_TEST 0x0B71
#define GL_LEQUAL 0x0203
#define GL_DEPTH_BUFFER_BIT 0x0100
#define GL_LUMINANCE 0x1909
#define GL_LUMINANCE8 0x8040
#define GL_TRIANGLE_FAN 0x0006
#define R3D_PAGES (R3D_MAXMAT * 4)
#define R3D_STALE 50                /* frames a polygon list survives without a redraw */

static const char vs3d_src[] =
    "#version 110\n"
    "uniform int persp;\n"
    "uniform vec2 zr;\n"              /* depth range: min, 1 / (max - min) */
    "varying vec4 t;\n"
    "void main() {\n"
    "  t = gl_MultiTexCoord0;\n"      /* u, v (texels), shade row, page */
    "  vec4 v = gl_Vertex;\n"         /* x, y (game pixels), view depth */
    /* The game's spans (FPU in truncate mode) fill pixel p when left < p <= right,
     * i.e. it samples pixel p at x = p, and row r at about y = r + 0.5. */
    "  float xn = (v.x + 0.5) / 320.0 - 1.0;\n"
    "  float yn = v.y / 216.0 - 1.0;\n"           /* row 0 at the bottom of the FBO = game row 0 */
    "  float zn = clamp((v.z - zr.x) * zr.y, 0.0, 1.0) * 2.0 - 1.0;\n"
    "  float w = persp != 0 ? max(v.z, 0.001) : 1.0;\n"
    "  gl_Position = vec4(xn * w, yn * w, zn * w, w);\n"
    "}\n";

static const char fs3d_src[] =
    "#version 110\n"
    "uniform sampler2D pages;\n"      /* 256 x 256*16 texture indices */
    "uniform sampler2D shades;\n"     /* 256 x 22*4 colours */
    "uniform int hd;\n"
    "uniform sampler2D hdTex;\n"      /* AI-upscaled pages, 1024 x 1024*16 */
    "uniform float hdOk[16];\n"
    "uniform float refGain[4];\n"    /* ... and how much they were brightened */
    "uniform vec3 rowRatio[88];\n"   /* per model and shade row: brightness / reference row */
    "varying vec4 t;\n"
    "float idx(vec2 p, float page) {\n"
    "  p = mod(floor(p), 256.0);\n"
    "  return floor(texture2D(pages, vec2(p.x + 0.5, page * 256.0 + p.y + 0.5) / vec2(256.0, 4096.0)).r * 255.0 + 0.5);\n"
    "}\n"
    "vec3 pal(float i, float row) {\n"
    "  return texture2D(shades, vec2((i + 0.5) / 256.0, (row + 0.5) / 88.0)).rgb;\n"
    "}\n"
    "void main() {\n"
    "  float page = floor(t.w + 0.5);\n"
    "  float rb = floor(page / 4.0) * 22.0;\n"
    "  if (hd == 0) {\n"              /* as the game draws it */
    "    float i = idx(t.xy, page);\n"
    "    if (i < 0.5) discard;\n"
    "    gl_FragColor = vec4(pal(i, rb + clamp(floor(t.z), 0.0, 21.0)), 1.0);\n"
    "    return;\n"
    "  }\n"
    "  float s = clamp(t.z - 0.5, 0.0, 21.0);\n"   /* smooth shading, same average level */
    "  float s0 = floor(s), s1 = min(s0 + 1.0, 21.0), fs = s - s0;\n"
    "  vec2 p = t.xy - 0.5, b = floor(p), f = p - b;\n"
    /* Magnified texels: shorten the blend between neighbours to about half a
     * texel (or one screen pixel), so texture detail stays crisp without
     * turning into visible squares; minified texels keep plain bilinear. */
    "  vec2 bw = clamp(fwidth(t.xy), vec2(0.55), vec2(1.0));\n"
    "  f = clamp((f - 0.5) / bw + 0.5, 0.0, 1.0);\n"
    "  vec4 acc = vec4(0.0);\n"
    "  float i; float w;\n"
    "  i = idx(b, page); w = (1.0 - f.x) * (1.0 - f.y);\n"
    "  if (i > 0.5) { acc += vec4(mix(pal(i, rb + s0), pal(i, rb + s1), fs), 1.0) * w; }\n"
    "  i = idx(b + vec2(1.0, 0.0), page); w = f.x * (1.0 - f.y);\n"
    "  if (i > 0.5) { acc += vec4(mix(pal(i, rb + s0), pal(i, rb + s1), fs), 1.0) * w; }\n"
    "  i = idx(b + vec2(0.0, 1.0), page); w = (1.0 - f.x) * f.y;\n"
    "  if (i > 0.5) { acc += vec4(mix(pal(i, rb + s0), pal(i, rb + s1), fs), 1.0) * w; }\n"
    "  i = idx(b + vec2(1.0, 1.0), page); w = f.x * f.y;\n"
    "  if (i > 0.5) { acc += vec4(mix(pal(i, rb + s0), pal(i, rb + s1), fs), 1.0) * w; }\n"
    "  if (acc.a < 0.5) discard;\n"   /* transparent texels (index 0) */
    "  vec3 lit = acc.rgb / acc.a;\n"
    "  if (hdOk[int(page)] > 0.5) {\n"   /* HD texture, lit like the game lights the original */
    "    vec3 hdc = texture2D(hdTex, vec2(fract(t.x / 256.0), (page + fract(t.y / 256.0)) / 16.0)).rgb;\n"
    "    int mi = int(floor(page / 4.0));\n"
    "    vec3 rat = mix(rowRatio[mi * 22 + int(s0)], rowRatio[mi * 22 + int(s1)], fs);\n"
    "    lit = hdc / refGain[mi] * rat;\n"
    "  }\n"
    "  gl_FragColor = vec4(lit, 1.0);\n"
    "}\n";

/* Per game texel: r = HD character may be drawn here (dilated by one texel
 * so the sharper HD silhouette is not clipped), g = the game's pixel is the
 * character as our low-res redraw predicts. */
static const char fsvis_src[] =
    "#version 110\n"
    "uniform sampler2D tex;\n"
    "uniform sampler2D loChar;\n"
    "uniform sampler2D bgTex;\n"      /* original background, when identified */
    "uniform int useBg;\n"
    "uniform vec2 srcSize;\n"
    "vec3 fr(vec2 p) { return texture2D(tex, (p + 0.5) / srcSize).rgb; }\n"
    "vec4 lc(vec2 p) { return texture2D(loChar, (p + 0.5) / srcSize); }\n"
    "float dif(vec3 g, vec4 l) {\n"
    "  vec3 d = abs(g - l.rgb);\n"
    "  return l.a > 0.5 ? max(d.r, max(d.g, d.b)) : 1.0;\n"
    "}\n"
    "float isBg(vec2 p, vec3 g) {\n"      /* game pixel is exactly the scene background */
    "  vec3 b = abs(g - texture2D(bgTex, (p + 0.5) / srcSize).rgb);\n"
    "  return useBg != 0 && max(b.r, max(b.g, b.b)) < 0.025 ? 1.0 : 0.0;\n"
    "}\n"
    /* Both images come from the same 16-bit colours, so a character pixel matches
     * exactly; the neighbours allow for a texel of difference in sampling. */
    "float match(vec2 p) {\n"         /* game pixel == our pixel here or right next to it */
    "  vec4 l = lc(p);\n"
    "  if (l.a < 0.5) return 0.0;\n"
    "  vec3 g = fr(p);\n"
    "  if (isBg(p, g) > 0.5) return 0.0;\n"
    "  float d = dif(g, l);\n"
    "  d = min(d, dif(g, lc(p + vec2(1.0, 0.0))));\n"
    "  d = min(d, dif(g, lc(p - vec2(1.0, 0.0))));\n"
    "  d = min(d, dif(g, lc(p + vec2(0.0, 1.0))));\n"
    "  d = min(d, dif(g, lc(p - vec2(0.0, 1.0))));\n"
    "  return d < 0.01 ? 1.0 : 0.0;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = floor(gl_FragCoord.xy);\n"
    "  float m = match(p), v = m;\n"
    "  if (lc(p).a < 0.5) {\n"
    "    v = max(max(match(p + vec2(1.0, 0.0)), match(p - vec2(1.0, 0.0))),\n"
    "            max(match(p + vec2(0.0, 1.0)), match(p - vec2(0.0, 1.0))));\n"
    /* a game edge pixel just outside our silhouette: not background, and the
     * colour of the character next to it */
    "    vec3 g = fr(p), b = abs(g - texture2D(bgTex, (p + 0.5) / srcSize).rgb);\n"
    "    if (useBg != 0 && max(b.r, max(b.g, b.b)) > 0.06) {\n"
    "      float d = min(min(dif(g, lc(p + vec2(1.0, 0.0))), dif(g, lc(p - vec2(1.0, 0.0)))),\n"
    "                    min(dif(g, lc(p + vec2(0.0, 1.0))), dif(g, lc(p - vec2(0.0, 1.0)))));\n"
    "      m = d < 0.01 ? 1.0 : 0.0;\n"
    "    }\n"
    "  }\n"
    "  gl_FragColor = vec4(v, m, 0.0, 1.0);\n"
    "}\n";

static u32 g_prog3d, g_progvis;
static int u3_persp, u3_zr, u3_hd, uv_usebg, u3_hdok, u3_refgain, u3_rowratio;
static u32 g_t_pages, g_t_shades, g_t_lo, g_t_vis, g_t_hi;
static u32 g_fb_lo, g_fb_vis, g_fb_hi, g_rb_lo, g_rb_hi;
static int g_hi_w, g_hi_h;
static R3POLY *g_list;              /* last captured polygon list (render thread copy) */
static int g_nlist, g_list_age;
static float g_zmin, g_zmax;
static u32 *g_shade_tmp;
static int g_r3_frames, g_r3_foreign, g_r3_dropped, g_r3_mats;
static const char *g_r3_err = "init";

static int resolve_fbo(void)
{
#define G(f) if (!(p##f = (f##_t)pwglGetProcAddress(#f))) return 0
    G(glGenFramebuffers); G(glBindFramebuffer); G(glFramebufferTexture2D);
    G(glGenRenderbuffers); G(glBindRenderbuffer); G(glRenderbufferStorage);
    G(glFramebufferRenderbuffer); G(glCheckFramebufferStatus);
    G(glMultiTexCoord2f); G(glMultiTexCoord4f); G(glUniform1f);
#undef G
    return pglActiveTexture != 0;
}

static u32 link(const char *vsrc, const char *fsrc)
{
    u32 vs = compile(GL_VERTEX_SHADER, vsrc), fs = compile(GL_FRAGMENT_SHADER, fsrc);
    if (!vs || !fs)
        return 0;
    u32 p = pglCreateProgram();
    int ok = 0;
    pglAttachShader(p, vs);
    pglAttachShader(p, fs);
    pglLinkProgram(p);
    pglGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

/* Create texture `tex` on unit `unit` (left bound there) with the given filter. */
static void make_tex(u32 *tex, int unit, int w, int h, u32 ifmt, u32 fmt, int linear)
{
    pglGenTextures(1, tex);
    pglActiveTexture(GL_TEXTURE0 + unit);
    pglBindTexture(GL_TEXTURE_2D, *tex);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    pglTexImage2D(GL_TEXTURE_2D, 0, (int)ifmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, 0);
}

static int make_fbo(u32 *fb, u32 tex, u32 *rb, int w, int h)
{
    pglGenFramebuffers(1, fb);
    pglBindFramebuffer(GL_FRAMEBUFFER, *fb);
    pglFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (rb) {
        pglGenRenderbuffers(1, rb);
        pglBindRenderbuffer(GL_RENDERBUFFER, *rb);
        pglRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
        pglFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, *rb);
    }
    int ok = pglCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    pglBindFramebuffer(GL_FRAMEBUFFER, 0);
    return ok;
}

static void r3d_status(void);

static void r3d_init(void)
{
    if (!resolve_fbo()) { g_r3_err = "no framebuffer objects"; return; }
    g_prog3d = link(vs3d_src, fs3d_src);
    g_progvis = link(vs_src, fsvis_src);
    if (!g_prog3d || !g_progvis) { g_r3_err = "shader"; return; }
    pglUseProgram(g_prog3d);
    pglUniform1i(pglGetUniformLocation(g_prog3d, "pages"), 5);
    pglUniform1i(pglGetUniformLocation(g_prog3d, "shades"), 6);
    u3_persp = pglGetUniformLocation(g_prog3d, "persp");
    u3_zr = pglGetUniformLocation(g_prog3d, "zr");
    u3_hd = pglGetUniformLocation(g_prog3d, "hd");
    u3_hdok = pglGetUniformLocation(g_prog3d, "hdOk");
    u3_refgain = pglGetUniformLocation(g_prog3d, "refGain");
    u3_rowratio = pglGetUniformLocation(g_prog3d, "rowRatio");
    pglUseProgram(g_progvis);
    pglUniform1i(pglGetUniformLocation(g_progvis, "tex"), 0);
    pglUniform1i(pglGetUniformLocation(g_progvis, "loChar"), 7);
    pglUniform1i(pglGetUniformLocation(g_progvis, "bgTex"), 1);
    uv_usebg = pglGetUniformLocation(g_progvis, "useBg");
    pglUniform2f(pglGetUniformLocation(g_progvis, "srcSize"), (float)SRC_W, (float)SRC_H);
    pglUseProgram(g_prog);

    make_tex(&g_t_vis, 3, SRC_W, SRC_H, GL_RGBA8, GL_BGRA, 1);
    make_tex(&g_t_hi, 4, 16, 16, GL_RGBA8, GL_BGRA, 1);
    make_tex(&g_t_pages, 5, 256, 256 * R3D_PAGES, GL_LUMINANCE8, GL_LUMINANCE, 0);
    make_tex(&g_t_shades, 6, 256, R3D_SHADE_ROWS * R3D_MAXMAT, GL_RGBA8, GL_BGRA, 0);
    make_tex(&g_t_lo, 7, SRC_W, SRC_H, GL_RGBA8, GL_BGRA, 0);
    pglActiveTexture(GL_TEXTURE0);
    pglBindTexture(GL_TEXTURE_2D, g_tex);
    if (!make_fbo(&g_fb_lo, g_t_lo, &g_rb_lo, SRC_W, SRC_H) ||
        !make_fbo(&g_fb_vis, g_t_vis, 0, SRC_W, SRC_H) ||
        !make_fbo(&g_fb_hi, g_t_hi, &g_rb_hi, 16, 16)) {
        g_r3_err = "framebuffer incomplete";
        return;
    }
    g_list = (R3POLY *)pVirtualAlloc(0, sizeof(R3POLY) * R3D_MAXP, 0x3000, 4);
    g_shade_tmp = (u32 *)pVirtualAlloc(0, R3D_SHADE_ROWS * 256 * 4, 0x3000, 4);
    for (int i = 0; i < 3; i++)
        g_r3slot[i] = (R3SLOT *)pVirtualAlloc(0, sizeof(R3SLOT), 0x3000, 4);
    if (!g_list || !g_shade_tmp || !g_r3slot[0] || !g_r3slot[1] || !g_r3slot[2]) {
        g_r3_err = "out of memory";
        return;
    }
    g_r3_err = "ok";
    __sync_synchronize();
    g_r3d_ok = 1;
}

static void r3t_page(int slot, const u8 *page, const u16 *shade);
static int ref_row(const u16 *shade);
static int g_r3t_ready, g_r3t_dumped, g_r3t_hd;
static float g_r3t_ok[R3D_MAXMAT * 4], g_r3t_ref[R3D_MAXMAT], g_r3t_gain[R3D_MAXMAT];
static float g_r3t_ratio[R3D_MAXMAT * R3D_SHADE_ROWS * 3];
static void row_ratios(const u16 *shade, int ref, float *out);
static float ref_gain(const u16 *shade, int ref);

/* A frame arrived: keep its polygons (and upload their textures) if it has any. */
static void r3d_take(R3SLOT *s)
{
    g_r3_frames++;
    g_r3_foreign = (int)s->foreign;
    g_r3_dropped = (int)s->dropped;
    if (!s->npolys) {
        if (g_nlist && ++g_list_age > R3D_STALE)
            g_nlist = 0;
        return;
    }
    g_list_age = 0;
    g_r3_mats = (int)s->nmats;
    for (u32 m = 0; m < s->nmats; m++) {
        for (int i = 0; i < R3D_SHADE_ROWS * 256; i++)
            g_shade_tmp[i] = g_lut[s->shade[m][i]];
        pglActiveTexture(GL_TEXTURE0 + 6);
        pglTexSubImage2D(GL_TEXTURE_2D, 0, 0, (int)m * R3D_SHADE_ROWS, 256, R3D_SHADE_ROWS,
                         GL_BGRA, GL_UNSIGNED_BYTE, g_shade_tmp);
        pglActiveTexture(GL_TEXTURE0 + 5);
        for (int k = 0; k < 4; k++)
            if (s->page_ok[m][k])
                pglTexSubImage2D(GL_TEXTURE_2D, 0, 0, ((int)m * 4 + k) * 256, 256, 256,
                                 GL_LUMINANCE, GL_UNSIGNED_BYTE, s->pages[m * 4 + k]);
        if (g_r3t_ready) {                          /* HD textures for this model */
            g_r3t_ref[m] = (float)ref_row(s->shade[m]);
            g_r3t_gain[m] = ref_gain(s->shade[m], (int)g_r3t_ref[m]);
            row_ratios(s->shade[m], (int)g_r3t_ref[m], g_r3t_ratio + m * R3D_SHADE_ROWS * 3);
            for (int k = 0; k < 4; k++)
                if (s->page_ok[m][k])
                    r3t_page((int)m * 4 + k, s->pages[m * 4 + k], s->shade[m]);
            pglActiveTexture(GL_TEXTURE0 + 5);
        }
    }
    pglActiveTexture(GL_TEXTURE0);
    u32 *d = (u32 *)g_list;
    const u32 *src = (const u32 *)s->polys;
    for (u32 i = 0; i < s->npolys * (sizeof(R3POLY) / 4); i++)
        d[i] = src[i];
    g_nlist = (int)s->npolys;
    float zmin = 1e30f, zmax = -1e30f;
    for (int i = 0; i < g_nlist; i++)
        for (int k = 0; k < g_list[i].n; k++) {
            float z = g_list[i].z[k];
            if (z < zmin) zmin = z;
            if (z > zmax) zmax = z;
        }
    g_zmin = zmin - 1.0f;
    g_zmax = zmax + 1.0f;
}

static void r3d_polys(int persp)
{
    pglUniform1i(u3_persp, persp);
    pglUniform1i(u3_hd, persp);
    pglUniform2f(u3_zr, g_zmin, 1.0f / (g_zmax - g_zmin));
    if (g_r3t_ready) {
        static const float none[R3D_MAXMAT * 4];
        pglUniform1fv(u3_hdok, R3D_MAXMAT * 4, persp && g_hd_on ? g_r3t_ok : none);
        pglUniform1fv(u3_refgain, R3D_MAXMAT, g_r3t_gain);
        pglUniform3fv(u3_rowratio, R3D_MAXMAT * R3D_SHADE_ROWS, g_r3t_ratio);
    }
    for (int i = 0; i < g_nlist; i++) {
        const R3POLY *p = &g_list[i];
        pglBegin(GL_TRIANGLE_FAN);
        for (int k = 0; k < p->n; k++) {
            pglTexCoord4f(p->u[k], p->v[k], (float)p->s[k], (float)p->page);
            pglVertex4f(p->x[k], p->y[k], p->z[k], 1.0f);
        }
        pglEnd();
    }
}

static void fullscreen_quad(void)
{
    pglBegin(GL_QUADS);
    pglTexCoord2f(0.0f, 1.0f); pglVertex2f(-1.0f, -1.0f);
    pglTexCoord2f(1.0f, 1.0f); pglVertex2f(1.0f, -1.0f);
    pglTexCoord2f(1.0f, 0.0f); pglVertex2f(1.0f, 1.0f);
    pglTexCoord2f(0.0f, 0.0f); pglVertex2f(-1.0f, 1.0f);
    pglEnd();
}

/* Passes 1-3 for a picture of w x h output pixels; returns 1 if the composite
 * should use them. */
static int r3d_render(int w, int h)
{
    if (!g_r3d_ok || !g_r3d_on || !g_nlist || g_mode == 2)
        return 0;
    int ss = w * 2 <= 8192 && h * 2 <= 8192 ? 2 : 1;
    if (w * ss != g_hi_w || h * ss != g_hi_h) {
        g_hi_w = w * ss;
        g_hi_h = h * ss;
        pglActiveTexture(GL_TEXTURE0 + 4);
        pglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_hi_w, g_hi_h, 0, GL_BGRA, GL_UNSIGNED_BYTE, 0);
        pglActiveTexture(GL_TEXTURE0);
        pglBindRenderbuffer(GL_RENDERBUFFER, g_rb_hi);
        pglRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, g_hi_w, g_hi_h);
    }
    pglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    pglEnable(GL_DEPTH_TEST);
    pglDepthFunc(GL_LEQUAL);
    pglUseProgram(g_prog3d);

    pglBindFramebuffer(GL_FRAMEBUFFER, g_fb_lo);           /* 1: as the game draws it */
    pglViewport(0, 0, SRC_W, SRC_H);
    pglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    r3d_polys(0);

    pglBindFramebuffer(GL_FRAMEBUFFER, g_fb_hi);           /* 3: high resolution */
    pglViewport(0, 0, g_hi_w, g_hi_h);
    pglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    r3d_polys(1);
    pglDisable(GL_DEPTH_TEST);

    pglBindFramebuffer(GL_FRAMEBUFFER, g_fb_vis);          /* 2: where it is visible */
    pglViewport(0, 0, SRC_W, SRC_H);
    pglUseProgram(g_progvis);
    pglUniform1i(uv_usebg, g_hd_on && g_bg_ok);
    fullscreen_quad();

    pglBindFramebuffer(GL_FRAMEBUFFER, 0);
    pglUseProgram(g_prog);
    pglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    return 1;
}

/* Diagnostics: HKCU\...\Discworld Noir\HD3DStatus (REG_SZ). */
static void r3d_status(void)
{
    char s[200], *p = s;
    p = put_s(p, "on="); p = put_i(p, g_r3d_on);
    p = put_s(p, " state="); p = put_s(p, g_r3_err);
    p = put_s(p, " frames="); p = put_i(p, g_r3_frames);
    p = put_s(p, " polys="); p = put_i(p, g_nlist);
    p = put_s(p, " models="); p = put_i(p, g_r3_mats);
    p = put_s(p, " age="); p = put_i(p, g_list_age);
    p = put_s(p, " foreign="); p = put_i(p, g_r3_foreign);
    p = put_s(p, " dropped="); p = put_i(p, g_r3_dropped);
    p = put_s(p, " hi="); p = put_i(p, g_hi_w); p = put_s(p, "x"); p = put_i(p, g_hi_h);
    p = put_s(p, " textures="); p = put_i(p, g_r3t_ready);
    p = put_s(p, " saved="); p = put_i(p, g_r3t_dumped);
    p = put_s(p, " hdtex="); p = put_i(p, g_r3t_hd);
    *p++ = 0;
    if (g_hkey)
        pRegSetValueExA(g_hkey, "HD3DStatus", 0, 1 /* REG_SZ */, s, (u32)(p - s));
}

/* ---- HD text ----
 * noirtext.c records every letter the game draws this frame (position, 16-bit
 * pixels, base and text colour).  The render thread keeps a list of letters on
 * screen: new ones are added, and every letter is checked against the frame
 * each time (most of its pixels must still be there exactly), so text that
 * isn't redrawn every frame stays, and text that has gone is dropped.  The
 * letters go into an atlas and are drawn over the picture at output
 * resolution: the letter's shape is the bilinear blend of its coverage cut at
 * one half, anti-aliased over one screen pixel, which turns the pixel steps
 * into smooth outlines.  Where the game's frame no longer shows a letter's
 * pixel (the cursor, something in front) that part isn't drawn.  With an HD
 * background, the game's own low-res letters underneath are replaced by the
 * background (mask pass) so they don't show as a blurry halo. */
#define TX_ATLAS 1024
#define GL_BLEND 0x0BE2

typedef struct { s16 x, y; u16 w, h; u32 src; u32 off; int ax, ay; } TXLIVE;
static TXLIVE *g_tl[2];
static u32 *g_tpx[2];               /* resolved BGRA pixels for g_tl[] */
static int g_tcur, g_ntl;
static u32 *g_atlas;
static u32 g_prog_txt, g_t_atlas, g_t_tmask, g_fb_tmask;
static int ut_mask, ut_flip;
static int g_tx_capt, g_tx_drop;
static const char *g_tx_err = "init";

static const char vstxt_src[] =
    "#version 110\n"
    "uniform float flip;\n"           /* 1: mask FBO (row 0 at the bottom), -1: screen */
    "varying vec4 g;\n"               /* letter texel x, y; atlas origin x, y */
    "varying vec2 org;\n"             /* letter origin in the frame */
    "void main() {\n"
    "  g = gl_MultiTexCoord0;\n"
    "  org = gl_MultiTexCoord1.xy;\n"
    "  gl_Position = vec4(gl_Vertex.x / 320.0 - 1.0, flip * (gl_Vertex.y / 216.0 - 1.0), 0.0, 1.0);\n"
    "}\n";

static const char fstxt_src[] =
    "#version 110\n"
    "uniform sampler2D atlas;\n"      /* premultiplied letter pixels, 1-texel clear border */
    "uniform sampler2D tex;\n"        /* the game's frame */
    "uniform vec2 srcSize;\n"
    "uniform int mask;\n"
    "varying vec4 g;\n"
    "varying vec2 org;\n"
    "vec4 at(vec2 t) { return texture2D(atlas, (g.zw + t + 0.5) / 1024.0); }\n"
    "float covered(vec2 t) {\n"       /* the frame doesn't show this letter pixel */
    "  vec4 a = at(t);\n"
    "  if (a.a < 0.5) return 0.0;\n"
    "  vec3 d = abs(texture2D(tex, (org + t + 0.5) / srcSize).rgb - a.rgb);\n"
    "  return max(d.r, max(d.g, d.b)) < 0.01 ? 0.0 : 1.0;\n"
    "}\n"
    "void main() {\n"
    "  if (mask != 0) {\n"            /* game texels that show a letter pixel */
    "    vec2 t = floor(g.xy);\n"
    "    if (at(t).a < 0.5 || covered(t) > 0.5) discard;\n"
    "    gl_FragColor = vec4(1.0);\n"
    "    return;\n"
    "  }\n"
    "  vec2 p = g.xy - 0.5, b = floor(p), f = p - b;\n"
    "  float o = mix(mix(covered(b), covered(b + vec2(1.0, 0.0)), f.x),\n"
    "                mix(covered(b + vec2(0.0, 1.0)), covered(b + vec2(1.0, 1.0)), f.x), f.y);\n"
    "  if (o > 0.999) discard;\n"
    /* Cubic B-spline over 4x4 texels: a smooth reconstruction of the letter.
     * Two layers - the fill (text-colour pixels, alpha 255) and the rest of the
     * letter (outline/shadow, alpha 254) - are each cut at one half, so both the
     * outer edge and the fill/outline boundary become smooth curves. */
    "  vec2 f2 = f * f, f3 = f2 * f;\n"
    "  vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0, w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;\n"
    "  vec2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0, w3 = f3 / 6.0;\n"
    "  float cov = 0.0, fil = 0.0, ow = 0.0, fw = 0.0;\n"
    "  vec3 oc = vec3(0.0), fc = vec3(0.0);\n"
    "  for (int j = 0; j < 4; j++) {\n"
    "    float wy = j == 0 ? w0.y : (j == 1 ? w1.y : (j == 2 ? w2.y : w3.y));\n"
    "    for (int i = 0; i < 4; i++) {\n"
    "      float w = wy * (i == 0 ? w0.x : (i == 1 ? w1.x : (i == 2 ? w2.x : w3.x)));\n"
    "      vec4 a = at(b + vec2(float(i) - 1.0, float(j) - 1.0));\n"
    "      if (a.a > 0.5) {\n"
    "        cov += w;\n"
    "        if (a.a > 0.998) { fil += w; fc += a.rgb * w; fw += w; }\n"
    "        else { oc += a.rgb * w; ow += w; }\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  if (cov < 0.01) discard;\n"
    "  fc = fw > 0.0 ? fc / fw : oc / max(ow, 1e-4);\n"
    "  oc = ow > 0.0 ? oc / ow : fc;\n"
    "  float e = clamp(0.4 * length(fwidth(g.xy)), 0.02, 0.4);\n"   /* ~one output pixel */
    "  float a = smoothstep(0.5 - e, 0.5 + e, cov);\n"
    "  vec3 col = mix(oc, fc, smoothstep(0.5 - e, 0.5 + e, fil));\n"
    "  a *= 1.0 - o;\n"   /* soft cut-out where something covers the letter */
    "  gl_FragColor = vec4(col * a, a);\n"
    "}\n";

static void txt_status(void);

static void txt_init(void)
{
    g_prog_txt = link(vstxt_src, fstxt_src);
    if (!g_prog_txt) { g_tx_err = "shader"; return; }
    pglUseProgram(g_prog_txt);
    pglUniform1i(pglGetUniformLocation(g_prog_txt, "atlas"), 9);
    pglUniform1i(pglGetUniformLocation(g_prog_txt, "tex"), 0);
    pglUniform2f(pglGetUniformLocation(g_prog_txt, "srcSize"), (float)SRC_W, (float)SRC_H);
    ut_mask = pglGetUniformLocation(g_prog_txt, "mask");
    ut_flip = pglGetUniformLocation(g_prog_txt, "flip");
    pglUseProgram(g_prog);
    make_tex(&g_t_tmask, 8, SRC_W, SRC_H, GL_RGBA8, GL_BGRA, 1);
    make_tex(&g_t_atlas, 9, TX_ATLAS, TX_ATLAS, GL_RGBA8, GL_BGRA, 0);
    pglActiveTexture(GL_TEXTURE0);
    pglBindTexture(GL_TEXTURE_2D, g_tex);
    if (!make_fbo(&g_fb_tmask, g_t_tmask, 0, SRC_W, SRC_H)) { g_tx_err = "framebuffer incomplete"; return; }
    for (int i = 0; i < 2; i++) {
        g_tl[i] = (TXLIVE *)pVirtualAlloc(0, sizeof(TXLIVE) * TX_MAXG, 0x3000, 4);
        g_tpx[i] = (u32 *)pVirtualAlloc(0, TX_POOL * 4, 0x3000, 4);
        if (!g_tl[i] || !g_tpx[i]) { g_tx_err = "out of memory"; return; }
    }
    g_atlas = (u32 *)pVirtualAlloc(0, TX_ATLAS * TX_ATLAS * 4, 0x3000, 4);
    for (int i = 0; i < 3; i++)
        g_txslot[i] = (TXSLOT *)pVirtualAlloc(0, sizeof(TXSLOT), 0x3000, 4);
    if (!g_atlas || !g_txslot[0] || !g_txslot[1] || !g_txslot[2]) { g_tx_err = "out of memory"; return; }
    g_tx_err = "ok";
    __sync_synchronize();
    g_txt_ok = 1;
}

/* Does the frame still show (most of) this letter? */
static int txt_valid(const TXLIVE *t, const u32 *px, const u32 *frame)
{
    int seen = 0, match = 0;
    for (int j = 0; j < t->h; j++) {
        int fy = t->y + j;
        if (fy < 0 || fy >= SRC_H)
            continue;
        for (int i = 0; i < t->w; i++) {
            int fx = t->x + i;
            u32 c = px[j * t->w + i];
            if (!c || fx < 0 || fx >= SRC_W)
                continue;
            seen++;
            match += ((frame[fy * SRC_W + fx] ^ c) & 0xFFFFFF) == 0;
        }
    }
    return seen > 0 && match * 2 >= seen;
}

/* A frame arrived: update the list of letters on screen and the atlas. */
static void txt_take(TXSLOT *s, const u32 *frame)
{
    int nx = g_tcur ^ 1, n = 0;
    TXLIVE *out = g_tl[nx];
    u32 *opx = g_tpx[nx], used = 0;
    g_tx_capt = (int)s->n;
    g_tx_drop = (int)s->dropped;
    for (u32 i = 0; i < s->n && n < TX_MAXG; i++) {        /* letters drawn this frame */
        const TXGLYPH *g = &s->g[i];
        u32 np = (u32)g->w * g->h;
        if (used + np > TX_POOL)
            break;
        TXLIVE *t = &out[n];
        t->x = g->x; t->y = g->y; t->w = g->w; t->h = g->h; t->src = g->src; t->off = used;
        for (u32 k = 0; k < np; k++) {
            u16 p = s->px[g->off + k];
            opx[used + k] = p == 0xF81F ? 0 : p == g->base ? g_lut[g->colour] : g_lut[p] - 0x01000000u;
        }
        if (txt_valid(t, opx + used, frame)) {
            used += np;
            n++;
        }
    }
    int fresh = n;
    TXLIVE *old = g_tl[g_tcur];
    for (int j = 0; j < g_ntl && n < TX_MAXG; j++) {       /* letters still on screen */
        const TXLIVE *o = &old[j];
        int dup = 0;
        for (int i = 0; i < fresh && !dup; i++)
            dup = out[i].src == o->src && out[i].x == o->x && out[i].y == o->y;
        u32 np = (u32)o->w * o->h;
        if (dup || used + np > TX_POOL || !txt_valid(o, g_tpx[g_tcur] + o->off, frame))
            continue;
        out[n] = *o;
        out[n].off = used;
        for (u32 k = 0; k < np; k++)
            opx[used + k] = g_tpx[g_tcur][o->off + k];
        used += np;
        n++;
    }
    g_tcur = nx;
    /* shelf-pack the atlas, each letter with a two-texel clear border */
    int ax = 0, ay = 0, rowh = 0, keep = 0;
    for (int i = 0; i < n; i++) {
        TXLIVE *t = &out[i];
        int bw = t->w + 4, bh = t->h + 4;
        if (ax + bw > TX_ATLAS) { ax = 0; ay += rowh; rowh = 0; }
        if (ay + bh > TX_ATLAS)
            break;
        t->ax = ax + 2;
        t->ay = ay + 2;
        for (int y = 0; y < bh; y++)
            for (int x = 0; x < bw; x++) {
                int gx = x - 2, gy = y - 2;
                g_atlas[(ay + y) * TX_ATLAS + ax + x] =
                    gx >= 0 && gy >= 0 && gx < t->w && gy < t->h ? opx[t->off + gy * t->w + gx] : 0;
            }
        ax += bw;
        if (bh > rowh) rowh = bh;
        keep = i + 1;
    }
    g_ntl = keep;
    int rows = ay + rowh;
    if (rows > 0) {
        pglActiveTexture(GL_TEXTURE0 + 9);
        pglTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, TX_ATLAS, rows, GL_BGRA, GL_UNSIGNED_BYTE, g_atlas);
        pglActiveTexture(GL_TEXTURE0);
    }
}

static void txt_quads(void)
{
    for (int i = 0; i < g_ntl; i++) {
        const TXLIVE *t = &g_tl[g_tcur][i];
        float x0 = (float)t->x - 1.5f, y0 = (float)t->y - 1.5f;
        float x1 = (float)(t->x + t->w) + 1.5f, y1 = (float)(t->y + t->h) + 1.5f;
        float w = (float)t->w + 1.5f, h = (float)t->h + 1.5f, ax = (float)t->ax, ay = (float)t->ay;
        pglBegin(GL_QUADS);
        pglMultiTexCoord2f(GL_TEXTURE0 + 1, (float)t->x, (float)t->y);
        pglTexCoord4f(-1.5f, -1.5f, ax, ay); pglVertex2f(x0, y0);
        pglTexCoord4f(w, -1.5f, ax, ay);     pglVertex2f(x1, y0);
        pglTexCoord4f(w, h, ax, ay);         pglVertex2f(x1, y1);
        pglTexCoord4f(-1.5f, h, ax, ay);     pglVertex2f(x0, y1);
        pglEnd();
    }
}

static int txt_active(void)
{
    return g_txt_ok && g_txt_on && g_ntl && g_mode != 2;
}

/* Mask pass: which game texels show a letter pixel (used to hide the low-res text). */
static int spr_active(void);
static void spr_quads(int mask);

/* Overlay mask pass: which game texels show a letter, so the composite can hide
 * the low-res letters.  HD pictures don't use it: their outline is cut from the
 * original's own shape, and the original underneath keeps overlapping pictures
 * (notebook strips) from showing a dark seam where both edges are soft.  The
 * return value says whether any overlay (letters or pictures) is to be drawn. */
static int txt_mask(void)
{
    int tx = txt_active(), sp = spr_active();
    if (!tx && !sp)
        return 0;
    pglBindFramebuffer(GL_FRAMEBUFFER, g_fb_tmask);
    pglViewport(0, 0, SRC_W, SRC_H);
    pglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    pglClear(GL_COLOR_BUFFER_BIT);
    pglBindFramebuffer(GL_FRAMEBUFFER, 0);
    pglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    if (!tx)
        return 1;
    pglBindFramebuffer(GL_FRAMEBUFFER, g_fb_tmask);
    pglViewport(0, 0, SRC_W, SRC_H);
    pglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    pglClear(GL_COLOR_BUFFER_BIT);
    pglUseProgram(g_prog_txt);
    pglUniform1i(ut_mask, 1);
    pglUniform1f(ut_flip, 1.0f);
    txt_quads();
    pglBindFramebuffer(GL_FRAMEBUFFER, 0);
    pglUseProgram(g_prog);
    pglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    return 1;
}

/* The letters themselves, over the picture (viewport = picture rectangle). */
static void txt_draw(void)
{
    pglUseProgram(g_prog_txt);
    pglUniform1i(ut_mask, 0);
    pglUniform1f(ut_flip, -1.0f);
    pglEnable(GL_BLEND);
    pglBlendFunc(1 /* GL_ONE */, 0x0303 /* GL_ONE_MINUS_SRC_ALPHA */);
    txt_quads();
    pglDisable(GL_BLEND);
    pglUseProgram(g_prog);
}

/* Diagnostics: HKCU\...\Discworld Noir\HDTextStatus (REG_SZ). */
static void txt_status(void)
{
    char s[160], *p = s;
    p = put_s(p, "on="); p = put_i(p, g_txt_on);
    p = put_s(p, " state="); p = put_s(p, g_tx_err);
    p = put_s(p, " letters="); p = put_i(p, g_ntl);
    p = put_s(p, " drawn="); p = put_i(p, g_tx_capt);
    p = put_s(p, " dropped="); p = put_i(p, g_tx_drop);
    *p++ = 0;
    if (g_hkey)
        pRegSetValueExA(g_hkey, "HDTextStatus", 0, 1 /* REG_SZ */, s, (u32)(p - s));
}

/* ---- HD 2D art (menus, notebook, icons, animation layers) ----
 * noirsprite.c records every picture the game draws this frame (image handle,
 * position, size).  The first time a handle is seen, a loader thread decodes
 * remaster\sprites\sd\<handle>.png (the original) and hd\<handle>.png (AI
 * upscaled); handles without files are remembered as missing.  Like letters,
 * pictures that are still on screen (at least half of their opaque pixels
 * match the frame exactly) are kept between frames.  Each is drawn over the
 * picture at output resolution from the HD image, only where the game's frame
 * still shows the original pixel, with its outline cut smoothly from the
 * original's coverage.  The overlay mask (shared with HD text) hides the
 * low-res picture underneath when an HD background is shown.  F12 toggles it
 * with the other AI-upscaled art. */
#define SPC_BITS 13
#define SPC_N (1 << SPC_BITS)
#define SPL_MAX 512
#define SPQ_N 1024
#define SP_BUDGET (640u << 20)      /* bytes of HD textures kept */
enum { SPC_EMPTY, SPC_QUEUED, SPC_DECODED, SPC_READY, SPC_MISSING };
typedef struct {
    u32 handle;
    volatile int state;
    int w, h, hw, hh;
    u32 *sd, *hd;                   /* decoded pixels (hd freed after upload) */
    u32 t_sd, t_hd;
    int last;                       /* frame it was last drawn */
} SPCACHE;
typedef struct { s16 x, y; u16 w, h; int c; } SPLIVE;

WAPI(void, glDeleteTextures, int, const u32 *);
WAPI(int, WriteFile, void *, const void *, u32, u32 *, void *);
WAPI(int, VirtualFree, void *, u32, u32);
static SPCACHE *g_spc;
static SPLIVE *g_spl[2];
static int g_spl_cur, g_nspl, g_sp_frame, g_sp_ready, g_sp_drawn;
static u32 g_sp_bytes;
static volatile u32 *g_spq, g_spq_head, g_spq_tail;   /* render -> loader */
static volatile u32 *g_spd, g_spd_head, g_spd_tail;   /* loader -> render */
static void *g_sp_event;
static u32 g_prog_spr;
static int us_mask, us_flip;
static volatile int g_spr_ok;
static SPSLOT *g_spslot[3];
static const char *g_sp_err = "init";

static const char vsspr_src[] =
    "#version 110\n"
    "uniform float flip;\n"
    "varying vec2 t;\n"               /* original texel coordinate */
    "varying vec4 o;\n"               /* origin x, y; size w, h */
    "void main() {\n"
    "  t = gl_MultiTexCoord0.xy;\n"
    "  o = gl_MultiTexCoord1;\n"
    "  gl_Position = vec4(gl_Vertex.x / 320.0 - 1.0, flip * (gl_Vertex.y / 216.0 - 1.0), 0.0, 1.0);\n"
    "}\n";

static const char fsspr_src[] =
    "#version 110\n"
    "uniform sampler2D sdTex;\n"      /* original picture (alpha 0 = transparent) */
    "uniform sampler2D hdTex;\n"      /* AI-upscaled picture */
    "uniform sampler2D tex;\n"        /* the game's frame */
    "uniform vec2 srcSize;\n"
    "uniform int mask;\n"
    "varying vec2 t;\n"
    "varying vec4 o;\n"
    "vec4 sd(vec2 p) {\n"
    "  if (p.x < 0.0 || p.y < 0.0 || p.x >= o.z || p.y >= o.w) return vec4(0.0);\n"
    "  return texture2D(sdTex, (p + 0.5) / o.zw);\n"
    "}\n"
    "float covered(vec2 p) {\n"       /* the frame doesn't show this picture pixel */
    "  vec4 a = sd(p);\n"
    "  if (a.a < 0.5) return 0.0;\n"
    "  vec3 d = abs(texture2D(tex, (o.xy + p + 0.5) / srcSize).rgb - a.rgb);\n"
    "  return max(d.r, max(d.g, d.b)) < 0.01 ? 0.0 : 1.0;\n"
    "}\n"
    "void main() {\n"
    "  if (mask != 0) {\n"
    "    vec2 q = floor(t);\n"
    "    if (sd(q).a < 0.5 || covered(q) > 0.5) discard;\n"
    "    gl_FragColor = vec4(1.0);\n"
    "    return;\n"
    "  }\n"
    "  vec2 p = t - 0.5, b = floor(p), f = p - b;\n"
    "  float c[16];\n"
    "  for (int j = 0; j < 4; j++)\n"
    "    for (int i = 0; i < 4; i++)\n"
    "      c[j * 4 + i] = covered(b + vec2(float(i) - 1.0, float(j) - 1.0));\n"
    "  float e00 = 0.0, e10 = 0.0, e01 = 0.0, e11 = 0.0;\n"
    "  for (int j = 0; j < 3; j++)\n"
    "    for (int i = 0; i < 3; i++) {\n"
    "      e00 = max(e00, c[j * 4 + i]);       e10 = max(e10, c[j * 4 + i + 1]);\n"
    "      e01 = max(e01, c[(j + 1) * 4 + i]); e11 = max(e11, c[(j + 1) * 4 + i + 1]);\n"
    "    }\n"
    "  float occ = mix(mix(e00, e10, f.x), mix(e01, e11, f.x), f.y);\n"
    "  if (occ > 0.999) discard;\n"
    "  vec2 f2 = f * f, f3 = f2 * f;\n"   /* cubic B-spline coverage of the original */
    "  vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0, w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;\n"
    "  vec2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0, w3 = f3 / 6.0;\n"
    "  float cov = 0.0;\n"
    "  for (int j = 0; j < 4; j++) {\n"
    "    float wy = j == 0 ? w0.y : (j == 1 ? w1.y : (j == 2 ? w2.y : w3.y));\n"
    "    for (int i = 0; i < 4; i++)\n"
    "      cov += wy * (i == 0 ? w0.x : (i == 1 ? w1.x : (i == 2 ? w2.x : w3.x)))\n"
    "             * step(0.5, sd(b + vec2(float(i) - 1.0, float(j) - 1.0)).a);\n"
    "  }\n"
    "  float e = clamp(0.4 * length(fwidth(t)), 0.02, 0.4);\n"
    "  float a = smoothstep(0.5 - e, 0.5 + e, cov);\n"
    "  if (a < 0.004) discard;\n"
    "  vec3 c = texture2D(hdTex, t / o.zw).rgb;\n"
    "  a *= 1.0 - occ;\n"   /* soft cut-out where something covers the picture */
    "  gl_FragColor = vec4(c * a, a);\n"
    "}\n";

static char *put_hex8(char *p, u32 v)
{
    for (int i = 7; i >= 0; i--)
        *p++ = "0123456789abcdef"[(v >> (i * 4)) & 15];
    *p = 0;
    return p;
}

/* Decode a PNG with GDI+ into BGRA (straight alpha). */
static u32 *decode_png(const char *path, int *w, int *h)
{
    u16 wpath[300];
    int i = 0;
    for (; path[i] && i < 299; i++)
        wpath[i] = (u8)path[i];
    wpath[i] = 0;
    void *bmp = 0;
    if (pGdipCreateBitmapFromFile(wpath, &bmp) != 0 || !bmp)
        return 0;
    u32 bw = 0, bh = 0;
    pGdipGetImageWidth(bmp, &bw);
    pGdipGetImageHeight(bmp, &bh);
    u32 *out = 0;
    GDIPRECT r = { 0, 0, (int)bw, (int)bh };
    GDIPDATA d;
    if (bw && bh && bw <= 4096 && bh <= 4096 &&
        pGdipBitmapLockBits(bmp, &r, 1, 0x26200A /* 32bppARGB */, &d) == 0) {
        out = (u32 *)pVirtualAlloc(0, bw * bh * 4, 0x3000, 4);
        if (out)
            for (u32 y = 0; y < bh; y++) {
                const u32 *row = (const u32 *)((const u8 *)d.scan0 + y * d.stride);
                for (u32 x = 0; x < bw; x++)
                    out[y * bw + x] = row[x];
            }
        pGdipBitmapUnlockBits(bmp, &d);
    }
    pGdipDisposeImage(bmp);
    *w = (int)bw;
    *h = (int)bh;
    return out;
}

/* A picture with no HD version yet: note its handle in remaster\sprites\wanted.txt
 * so remaster/make_hd_sprites.py (run by the launcher after playing) can upscale
 * it.  Pictures a few pixels across are too small for the upscaler. */
static void spr_want(const SPCACHE *e)
{
    if (!pWriteFile || e->w <= 12 || e->h <= 12)
        return;
    char path[300], line[12];
    game_path(path, sizeof path, "remaster\\sprites\\wanted.txt", 0, 0);
    void *f = pCreateFileA(path, 4 /* FILE_APPEND_DATA */, 1, 0, 4 /* OPEN_ALWAYS */, 0, 0);
    if (f == (void *)-1)
        return;
    char *q = put_hex8(line, e->handle);
    *q++ = '\r';
    *q++ = '\n';
    u32 n;
    pWriteFile(f, line, (u32)(q - line), &n, 0);
    pCloseHandle(f);
}

static u32 __stdcall spr_loader(void *arg)
{
    (void)arg;
    for (;;) {
        pWaitForSingleObject(g_sp_event, 200);
        while (g_spq_tail != g_spq_head) {
            int c = (int)g_spq[g_spq_tail % SPQ_N];
            g_spq_tail++;
            SPCACHE *e = &g_spc[c];
            char path[300], name[12];
            put_hex8(name, e->handle);
            game_path(path, sizeof path, "remaster\\sprites\\hd\\", name, ".png");
            u32 *hd = decode_png(path, &e->hw, &e->hh);
            u32 *sd = 0;
            int w = 0, h = 0;
            if (hd) {
                game_path(path, sizeof path, "remaster\\sprites\\sd\\", name, ".png");
                sd = decode_png(path, &w, &h);
            }
            if (!hd || !sd || w != e->w || h != e->h) {
                if (hd) pVirtualFree(hd, 0, 0x8000);
                if (sd) pVirtualFree(sd, 0, 0x8000);
                if (!hd)
                    spr_want(e);
                e->state = SPC_MISSING;
                continue;
            }
            for (int k = 0; k < w * h; k++)   /* transparent -> 0, opaque -> as the frame stores it */
                sd[k] = (sd[k] >> 24) < 128 ? 0 : (sd[k] | 0xFF000000u);
            e->sd = sd;
            e->hd = hd;
            __sync_synchronize();
            e->state = SPC_DECODED;
            g_spd[g_spd_head % SPQ_N] = (u32)c;
            g_spd_head++;
        }
    }
    return 0;
}

static void spr_init(void)
{
    if (!g_hd_ready) { g_sp_err = "no HD art support"; return; }
    pglDeleteTextures = (glDeleteTextures_t)ext_proc("opengl32.dll", "glDeleteTextures");
    pVirtualFree = (VirtualFree_t)ext_proc("kernel32.dll", "VirtualFree");
    pWriteFile = (WriteFile_t)ext_proc("kernel32.dll", "WriteFile");
    if (!pglDeleteTextures || !pVirtualFree) { g_sp_err = "missing functions"; return; }
    g_prog_spr = link(vsspr_src, fsspr_src);
    if (!g_prog_spr) { g_sp_err = "shader"; return; }
    pglUseProgram(g_prog_spr);
    pglUniform1i(pglGetUniformLocation(g_prog_spr, "sdTex"), 10);
    pglUniform1i(pglGetUniformLocation(g_prog_spr, "hdTex"), 11);
    pglUniform1i(pglGetUniformLocation(g_prog_spr, "tex"), 0);
    pglUniform2f(pglGetUniformLocation(g_prog_spr, "srcSize"), (float)SRC_W, (float)SRC_H);
    us_mask = pglGetUniformLocation(g_prog_spr, "mask");
    us_flip = pglGetUniformLocation(g_prog_spr, "flip");
    pglUseProgram(g_prog);
    g_spc = (SPCACHE *)pVirtualAlloc(0, sizeof(SPCACHE) * SPC_N, 0x3000, 4);
    g_spl[0] = (SPLIVE *)pVirtualAlloc(0, sizeof(SPLIVE) * SPL_MAX * 2, 0x3000, 4);
    g_spl[1] = g_spl[0] ? g_spl[0] + SPL_MAX : 0;
    g_spq = (volatile u32 *)pVirtualAlloc(0, SPQ_N * 8, 0x3000, 4);
    g_spd = g_spq ? g_spq + SPQ_N : 0;
    for (int i = 0; i < 3; i++)
        g_spslot[i] = (SPSLOT *)pVirtualAlloc(0, sizeof(SPSLOT), 0x3000, 4);
    g_sp_event = pCreateEventA(0, 0, 0, 0);
    u32 tid;
    if (!g_spc || !g_spl[0] || !g_spq || !g_spslot[0] || !g_spslot[1] || !g_spslot[2] || !g_sp_event ||
        !pCreateThread(0, 0, spr_loader, 0, 0, &tid)) {
        g_sp_err = "out of memory";
        return;
    }
    g_sp_err = "ok";
    __sync_synchronize();
    g_spr_ok = 1;
}

static int spr_lookup(u32 handle, int w, int h)
{
    u32 i = (handle * 2654435761u) >> (32 - SPC_BITS);
    for (int probes = 0; probes < 64; probes++, i = (i + 1) & (SPC_N - 1)) {
        SPCACHE *e = &g_spc[i];
        if (e->handle == handle)
            return (int)i;
        if (!e->handle) {
            if (g_spq_head - g_spq_tail >= SPQ_N)
                return -1;
            e->handle = handle;
            e->w = w;
            e->h = h;
            e->state = SPC_QUEUED;
            g_spq[g_spq_head % SPQ_N] = i;
            g_spq_head++;
            pSetEvent(g_sp_event);
            return (int)i;
        }
    }
    return -1;
}

static void spr_upload(void)
{
    while (g_spd_tail != g_spd_head) {
        SPCACHE *e = &g_spc[g_spd[g_spd_tail % SPQ_N]];
        g_spd_tail++;
        if (e->state != SPC_DECODED)
            continue;
        pglActiveTexture(GL_TEXTURE0 + 10);
        pglGenTextures(1, &e->t_sd);
        pglBindTexture(GL_TEXTURE_2D, e->t_sd);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        pglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, e->w, e->h, 0, GL_BGRA, GL_UNSIGNED_BYTE, e->sd);
        pglActiveTexture(GL_TEXTURE0 + 11);
        pglGenTextures(1, &e->t_hd);
        pglBindTexture(GL_TEXTURE_2D, e->t_hd);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        pglTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, 1);
        pglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, e->hw, e->hh, 0, GL_BGRA, GL_UNSIGNED_BYTE, e->hd);
        pglActiveTexture(GL_TEXTURE0);
        pglBindTexture(GL_TEXTURE_2D, g_tex);
        pVirtualFree(e->hd, 0, 0x8000);
        e->hd = 0;
        g_sp_bytes += (u32)(e->hw * e->hh) * 5 + (u32)(e->w * e->h) * 4;
        e->last = g_sp_frame;
        e->state = SPC_READY;
        g_sp_ready++;
    }
}

/* Over budget: forget HD pictures not drawn for a while (reloaded when needed). */
static void spr_evict(void)
{
    if (g_sp_bytes <= SP_BUDGET)
        return;
    for (int i = 0; i < SPC_N && g_sp_bytes > SP_BUDGET * 3 / 4; i++) {
        SPCACHE *e = &g_spc[i];
        if (e->state != SPC_READY || g_sp_frame - e->last < 100)
            continue;
        pglDeleteTextures(1, &e->t_sd);
        pglDeleteTextures(1, &e->t_hd);
        pVirtualFree(e->sd, 0, 0x8000);
        e->sd = 0;
        g_sp_bytes -= (u32)(e->hw * e->hh) * 5 + (u32)(e->w * e->h) * 4;
        g_sp_ready--;
        if (g_spq_head - g_spq_tail < SPQ_N) {         /* back in line for next time */
            e->state = SPC_QUEUED;
            g_spq[g_spq_head % SPQ_N] = (u32)i;
            g_spq_head++;
        } else {
            e->state = SPC_MISSING;
        }
    }
}

static int spr_valid(const SPLIVE *l, const u32 *frame)
{
    const SPCACHE *e = &g_spc[l->c];
    int seen = 0, match = 0;
    for (int j = 0; j < l->h; j += 2) {           /* every other pixel is plenty */
        int fy = l->y + j;
        if (fy < 0 || fy >= SRC_H)
            continue;
        for (int i = 0; i < l->w; i += 2) {
            int fx = l->x + i;
            u32 c = e->sd[j * l->w + i];
            if (!c || fx < 0 || fx >= SRC_W)
                continue;
            if (((c >> 16) & 255) < 40 && ((c >> 8) & 255) < 40 && (c & 255) < 40)
                continue;                           /* near black: matches too easily */
            seen++;
            match += ((frame[fy * SRC_W + fx] ^ c) & 0xFFFFFF) == 0;
        }
    }
    return seen > 0 && match * 2 >= seen;
}

/* A frame arrived: update the list of HD pictures on screen. */
static void spr_take(SPSLOT *s, const u32 *frame)
{
    g_sp_frame++;
    spr_upload();
    int nx = g_spl_cur ^ 1, n = 0;
    SPLIVE *out = g_spl[nx];
    for (u32 i = 0; i < s->n && n < SPL_MAX; i++) {        /* drawn this frame */
        const SPDRAW *d = &s->d[i];
        int c = spr_lookup(d->handle, d->w, d->h);
        if (c < 0 || g_spc[c].state != SPC_READY || g_spc[c].w != d->w || g_spc[c].h != d->h)
            continue;
        SPLIVE l = { d->x, d->y, d->w, d->h, c };
        if (spr_valid(&l, frame))
            out[n++] = l;
    }
    int fresh = n;
    for (int j = 0; j < g_nspl && n < SPL_MAX; j++) {      /* still on screen */
        const SPLIVE *o = &g_spl[g_spl_cur][j];
        int dup = 0;
        for (int i = 0; i < fresh && !dup; i++)
            dup = out[i].c == o->c && out[i].x == o->x && out[i].y == o->y;
        if (!dup && g_spc[o->c].state == SPC_READY && spr_valid(o, frame))
            out[n++] = *o;
    }
    g_spl_cur = nx;
    g_nspl = n;
    g_sp_drawn = (int)s->n;
    for (int i = 0; i < n; i++)
        g_spc[out[i].c].last = g_sp_frame;
    spr_evict();
}

static int spr_active(void)
{
    return g_spr_ok && g_hd_on && g_nspl && g_mode != 2;
}

static void spr_quads(int mask)
{
    pglUseProgram(g_prog_spr);
    pglUniform1i(us_mask, mask);
    pglUniform1f(us_flip, mask ? 1.0f : -1.0f);
    for (int i = 0; i < g_nspl; i++) {
        const SPLIVE *l = &g_spl[g_spl_cur][i];
        const SPCACHE *e = &g_spc[l->c];
        if (e->state != SPC_READY)
            continue;
        pglActiveTexture(GL_TEXTURE0 + 10);
        pglBindTexture(GL_TEXTURE_2D, e->t_sd);
        pglActiveTexture(GL_TEXTURE0 + 11);
        pglBindTexture(GL_TEXTURE_2D, e->t_hd);
        float x0 = (float)l->x - 1.5f, y0 = (float)l->y - 1.5f;
        float x1 = (float)(l->x + l->w) + 1.5f, y1 = (float)(l->y + l->h) + 1.5f;
        float w = (float)l->w + 1.5f, h = (float)l->h + 1.5f;
        pglBegin(GL_QUADS);
        pglMultiTexCoord4f(GL_TEXTURE0 + 1, (float)l->x, (float)l->y, (float)l->w, (float)l->h);
        pglTexCoord2f(-1.5f, -1.5f); pglVertex2f(x0, y0);
        pglTexCoord2f(w, -1.5f);     pglVertex2f(x1, y0);
        pglTexCoord2f(w, h);         pglVertex2f(x1, y1);
        pglTexCoord2f(-1.5f, h);     pglVertex2f(x0, y1);
        pglEnd();
    }
    pglActiveTexture(GL_TEXTURE0);
    pglBindTexture(GL_TEXTURE_2D, g_tex);
    pglUseProgram(g_prog);
}

static void spr_draw(void)
{
    pglEnable(GL_BLEND);
    pglBlendFunc(1 /* GL_ONE */, 0x0303 /* GL_ONE_MINUS_SRC_ALPHA */);
    spr_quads(0);
    pglDisable(GL_BLEND);
}

/* ---- HD character textures ----
 * Each 256x256 8-bit texture page the 3D renderer uses is identified by a hash
 * of its contents.  New pages are saved once to remaster\textures\dump\<hash>.bin
 * (the 65536 indices followed by the model's 22x256 shade table) so that
 * remaster\make_hd_textures.py can turn them into pictures and AI-upscale them.
 * If remaster\textures\hd\<hash>.png (1024x1024) exists it goes into the HD
 * texture atlas, and the high-resolution pass takes its colour from it, lit
 * with the game's own lighting: the per-channel ratio between the shade row
 * the game uses and the reference row the picture was made from. */
#define R3T_SEEN 2048
#define R3T_CACHE 24
#define R3T_SIZE 1024
WAPI(int, CreateDirectoryA, const char *, void *);
typedef struct { u32 hash; u32 *px; int last; } R3THD;
static u32 *g_r3t_seen;
static int g_r3t_nseen;
static u32 g_r3t_slot[R3D_PAGES];
static R3THD g_r3t_cache[R3T_CACHE];
static u32 g_t_hdpages;

static void r3t_init(void)
{
    pWriteFile = (WriteFile_t)ext_proc("kernel32.dll", "WriteFile");
    pCreateDirectoryA = (CreateDirectoryA_t)ext_proc("kernel32.dll", "CreateDirectoryA");
    pglUniform1fv = (glUniform1fv_t)pwglGetProcAddress("glUniform1fv");
    pglUniform3fv = (glUniform3fv_t)pwglGetProcAddress("glUniform3fv");
    if (!g_r3d_ok || !g_hd_ready || !pWriteFile || !pCreateDirectoryA || !pglUniform1fv || !pglUniform3fv || !pVirtualFree)
        return;
    g_r3t_seen = (u32 *)pVirtualAlloc(0, R3T_SEEN * 4, 0x3000, 4);
    if (!g_r3t_seen)
        return;
    char path[300];
    game_path(path, sizeof path, "remaster\\textures", 0, 0);
    pCreateDirectoryA(path, 0);
    game_path(path, sizeof path, "remaster\\textures\\dump", 0, 0);
    pCreateDirectoryA(path, 0);
    make_tex(&g_t_hdpages, 12, R3T_SIZE, R3T_SIZE * R3D_PAGES, GL_RGBA8, GL_BGRA, 1);
    pglActiveTexture(GL_TEXTURE0);
    pglBindTexture(GL_TEXTURE_2D, g_tex);
    pglUseProgram(g_prog3d);
    pglUniform1i(pglGetUniformLocation(g_prog3d, "hdTex"), 12);
    pglUseProgram(g_prog);
    g_r3t_ready = 1;
}

static u32 page_hash(const u8 *page)
{
    const u32 *p = (const u32 *)page;
    u32 h = 2166136261u;
    for (int i = 0; i < 65536 / 4; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

/* The HD picture is made from the brightest shade row (the first, if several
 * are equally bright), brightened so that its brightest colour is 240: Noir's
 * palettes are dark, and the upscaler works best on a well-exposed picture.
 * Both must match remaster/make_hd_textures.py. */
static int ref_row(const u16 *shade)
{
    u32 best = 0;
    int ref = 0;
    for (int r = 0; r < R3D_SHADE_ROWS; r++) {
        u32 sum = 0;
        for (int i = 0; i < 256; i++) {
            u32 c = g_lut[shade[r * 256 + i]];
            sum += ((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255);
        }
        if (sum > best) { best = sum; ref = r; }
    }
    return ref;
}

static float ref_gain(const u16 *shade, int ref)
{
    u32 mx = 0;
    for (int i = 1; i < 256; i++) {
        u32 c = g_lut[shade[ref * 256 + i]];
        u32 m = (c >> 16) & 255;
        if (((c >> 8) & 255) > m) m = (c >> 8) & 255;
        if ((c & 255) > m) m = c & 255;
        if (m > mx) mx = m;
    }
    float g = mx ? 240.0f / (float)mx : 1.0f;
    return g < 1.0f ? 1.0f : g > 8.0f ? 8.0f : g;
}

/* How much brighter each shade row is than the reference row, per channel,
 * averaged over the whole palette: one smooth factor per lighting level, so
 * rounding in individual dark 16-bit colours doesn't make the HD texture
 * blotchy. */
static void row_ratios(const u16 *shade, int ref, float *out)
{
    float rs[3] = { 0, 0, 0 };
    for (int i = 1; i < 256; i++) {
        u32 c = g_lut[shade[ref * 256 + i]];
        rs[0] += (float)((c >> 16) & 255); rs[1] += (float)((c >> 8) & 255); rs[2] += (float)(c & 255);
    }
    for (int r = 0; r < R3D_SHADE_ROWS; r++) {
        float sum[3] = { 0, 0, 0 };
        for (int i = 1; i < 256; i++) {
            u32 c = g_lut[shade[r * 256 + i]];
            sum[0] += (float)((c >> 16) & 255); sum[1] += (float)((c >> 8) & 255); sum[2] += (float)(c & 255);
        }
        for (int k = 0; k < 3; k++)
            out[r * 3 + k] = rs[k] > 0.0f ? sum[k] / rs[k] : 1.0f;
    }
}

static void r3t_dump(u32 h, const u8 *page, const u16 *shade)
{
    char path[300], name[12];
    put_hex8(name, h);
    game_path(path, sizeof path, "remaster\\textures\\dump\\", name, ".bin");
    void *f = pCreateFileA(path, 0x40000000 /* GENERIC_WRITE */, 0, 0, 1 /* CREATE_NEW */, 0, 0);
    if (f == (void *)-1)
        return;                                     /* already saved */
    u32 n;
    pWriteFile(f, page, 65536, &n, 0);
    pWriteFile(f, shade, R3D_SHADE_ROWS * 256 * 2, &n, 0);
    pCloseHandle(f);
    g_r3t_dumped++;
}

static u32 *r3t_hd(u32 h)
{
    int free_i = 0;
    for (int i = 0; i < R3T_CACHE; i++) {
        if (g_r3t_cache[i].hash == h && g_r3t_cache[i].px) {
            g_r3t_cache[i].last = g_r3_frames;
            return g_r3t_cache[i].px;
        }
        if (g_r3t_cache[i].last < g_r3t_cache[free_i].last)
            free_i = i;
    }
    char path[300], name[12];
    put_hex8(name, h);
    game_path(path, sizeof path, "remaster\\textures\\hd\\", name, ".png");
    int w = 0, hh = 0;
    u32 *px = decode_png(path, &w, &hh);
    if (px && (w != R3T_SIZE || hh != R3T_SIZE)) {
        pVirtualFree(px, 0, 0x8000);
        px = 0;
    }
    if (!px)
        return 0;
    R3THD *e = &g_r3t_cache[free_i];
    if (e->px)
        pVirtualFree(e->px, 0, 0x8000);
    e->hash = h;
    e->px = px;
    e->last = g_r3_frames;
    g_r3t_hd++;
    return px;
}

/* A texture page is in atlas slot `slot` this frame. */
static void r3t_page(int slot, const u8 *page, const u16 *shade)
{
    if (!g_r3t_ready)
        return;
    u32 h = page_hash(page);
    if (h == g_r3t_slot[slot] && g_r3t_slot[slot])
        return;
    g_r3t_slot[slot] = h;
    int seen = 0;
    for (int i = 0; i < g_r3t_nseen && !seen; i++)
        seen = g_r3t_seen[i] == h;
    if (!seen) {
        if (g_r3t_nseen < R3T_SEEN)
            g_r3t_seen[g_r3t_nseen++] = h;
        r3t_dump(h, page, shade);
    }
    u32 *px = r3t_hd(h);
    g_r3t_ok[slot] = px ? 1.0f : 0.0f;
    if (px) {
        pglActiveTexture(GL_TEXTURE0 + 12);
        pglTexSubImage2D(GL_TEXTURE_2D, 0, 0, slot * R3T_SIZE, R3T_SIZE, R3T_SIZE, GL_BGRA, GL_UNSIGNED_BYTE, px);
        pglActiveTexture(GL_TEXTURE0);
    }
}

/* Diagnostics: HKCU\...\Discworld Noir\HDArtStatus (REG_SZ). */
static void spr_status(void)
{
    char s[160], *p = s;
    p = put_s(p, "on="); p = put_i(p, g_hd_on);
    p = put_s(p, " state="); p = put_s(p, g_sp_err);
    p = put_s(p, " shown="); p = put_i(p, g_nspl);
    p = put_s(p, " drawn="); p = put_i(p, g_sp_drawn);
    p = put_s(p, " loaded="); p = put_i(p, g_sp_ready);
    p = put_s(p, " mb="); p = put_i(p, (int)(g_sp_bytes >> 20));
    *p++ = 0;
    if (g_hkey)
        pRegSetValueExA(g_hkey, "HDArtStatus", 0, 1 /* REG_SZ */, s, (u32)(p - s));
}

/* ---- light glow and light rays (F9) ----
 * Works on the game frame at a quarter of its resolution: a bright pass keeps
 * pixels much brighter than their surroundings (lamps, windows, candles - not a
 * page of the notebook), two blurs of it give a tight and a wide halo, and the
 * few brightest spots, found by reading the bright pass back, send light rays
 * through the rain and fog (a radial blur of the bright pass towards each one).
 * The result is screen-blended over the finished picture. */
#define GL_W 160
#define GL_H 108
#define GL_LW 40
#define GL_LH 27
#define GL_MAXL 4
WAPI(void, glReadPixels, int, int, int, int, u32, u32, void *);
static int g_glow_ok;
static u32 g_pg_q, g_pg_bp, g_pg_blur, g_pg_shaft, g_pg_comp;
static u32 g_gt[7], g_gf[7];         /* q, bp, h1, g1, h2, g2, shafts */
static int ugb_src, ugb_step, ugb_out, ugs_l, ugs_n, ugp_txt, ugc_k;
static u8 *g_glow_px;
static float g_lights[GL_MAXL * 3];
static int g_nlights;
typedef void (__stdcall *glUniform4f_t)(int, float, float, float, float);
static glUniform4f_t pglUniform4f;

#define GLOW_VS \
    "#version 110\n" \
    "void main() { gl_Position = gl_Vertex; }\n"

static const char fsg_q[] =             /* 640x432 frame -> 160x108, 4x4 box */
    "#version 110\n"
    "uniform sampler2D tex;\n"
    "void main() {\n"
    "  vec2 b = floor(gl_FragCoord.xy) * 4.0;\n"
    "  vec3 s = vec3(0.0);\n"
    "  for (float j = 0.0; j < 4.0; j += 1.0)\n"
    "    for (float i = 0.0; i < 4.0; i += 1.0)\n"
    "      s += texture2D(tex, (b + vec2(i, j) + 0.5) / vec2(640.0, 432.0)).rgb;\n"
    "  gl_FragColor = vec4(s / 16.0, 1.0);\n"
    "}\n";

static const char fsg_bp[] =            /* bright pass: much brighter than the surroundings */
    "#version 110\n"
    "uniform sampler2D q;\n"
    "uniform sampler2D txtMask;\n"
    "uniform int useTxt;\n"
    "const vec2 S = vec2(160.0, 108.0);\n"
    "float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "void main() {\n"
    "  vec2 uv = gl_FragCoord.xy / S;\n"
    "  vec3 c = texture2D(q, uv).rgb;\n"
    "  float m = 0.0;\n"
    "  for (float j = -2.0; j <= 2.0; j += 1.0)\n"
    "    for (float i = -2.0; i <= 2.0; i += 1.0)\n"
    "      m += lum(texture2D(q, uv + vec2(i, j) * 5.0 / S).rgb);\n"
    "  m /= 25.0;\n"
    "  float l = lum(c);\n"
    "  float w = smoothstep(0.28, 0.6, l) * smoothstep(0.05, 0.2, l - m);\n"
    "  if (useTxt != 0) {\n"            /* the letters are not lights */
    "    float t = 0.0;\n"
    "    for (float j = 0.0; j < 4.0; j += 1.0)\n"
    "      for (float i = 0.0; i < 4.0; i += 1.0)\n"
    "        t = max(t, texture2D(txtMask, (floor(gl_FragCoord.xy) * 4.0 + vec2(i, j) + 0.5) / vec2(640.0, 432.0)).r);\n"
    "    w *= 1.0 - t;\n"
    "  }\n"
    "  gl_FragColor = vec4(c * w, w);\n"
    "}\n";

static const char fsg_blur[] =          /* 9-tap Gaussian along `stp` (source uv units) */
    "#version 110\n"
    "uniform sampler2D src;\n"
    "uniform vec2 stp;\n"
    "uniform vec2 outSize;\n"
    "void main() {\n"
    "  vec2 uv = gl_FragCoord.xy / outSize;\n"
    "  vec4 s = texture2D(src, uv) * 0.2270;\n"
    "  s += (texture2D(src, uv + stp) + texture2D(src, uv - stp)) * 0.1945;\n"
    "  s += (texture2D(src, uv + 2.0 * stp) + texture2D(src, uv - 2.0 * stp)) * 0.1216;\n"
    "  s += (texture2D(src, uv + 3.0 * stp) + texture2D(src, uv - 3.0 * stp)) * 0.0541;\n"
    "  s += (texture2D(src, uv + 4.0 * stp) + texture2D(src, uv - 4.0 * stp)) * 0.0162;\n"
    "  gl_FragColor = s;\n"
    "}\n";

static const char fsg_shaft[] =         /* light rays: radial blur of the bright pass */
    "#version 110\n"
    "uniform sampler2D bp;\n"
    "uniform vec3 lights[4];\n"         /* uv, strength */
    "uniform int nLights;\n"
    "const vec2 S = vec2(160.0, 108.0);\n"
    "void main() {\n"
    "  vec2 uv = gl_FragCoord.xy / S;\n"
    "  vec3 acc = vec3(0.0);\n"
    "  for (int k = 0; k < 4; k++) {\n"
    "    if (k >= nLights) break;\n"
    "    vec2 d = lights[k].xy - uv;\n"
    "    float dist = length(d * vec2(1.48, 1.0));\n"
    "    if (dist > 0.45) continue;\n"
    "    vec3 s = vec3(0.0); float decay = 1.0;\n"
    "    for (float i = 0.0; i < 24.0; i += 1.0) {\n"
    "      s += texture2D(bp, uv + d * (i / 24.0)).rgb * decay;\n"
    "      decay *= 0.96;\n"
    "    }\n"
    "    float fall = 1.0 - smoothstep(0.05, 0.45, dist);\n"
    "    acc += s / 24.0 * lights[k].z * fall;\n"
    "  }\n"
    "  gl_FragColor = vec4(acc, 1.0);\n"
    "}\n";

static const char fsg_comp[] =          /* screen-blended over the picture */
    "#version 110\n"
    "uniform sampler2D g1;\n"
    "uniform sampler2D g2;\n"
    "uniform sampler2D sh;\n"
    "uniform vec4 k;\n"                  /* x,y,w,h of the picture in window pixels */
    "void main() {\n"
    "  vec2 uv = (gl_FragCoord.xy - k.xy) / k.zw;\n"
    "  uv.y = 1.0 - uv.y;\n"
    "  vec3 c = texture2D(g1, uv).rgb * 0.45 + texture2D(g2, uv).rgb * 0.35 + texture2D(sh, uv).rgb * 0.6;\n"
    "  gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
    "}\n";

static void glow_init(void)
{
    pglReadPixels = (glReadPixels_t)ext_proc("opengl32.dll", "glReadPixels");
    pglUniform3fv = (glUniform3fv_t)pwglGetProcAddress("glUniform3fv");
    pglUniform4f = (glUniform4f_t)pwglGetProcAddress("glUniform4f");
    if (!pglReadPixels || !pglUniform3fv || !pglUniform4f || !pglGenFramebuffers)
        return;
    g_pg_q = link(GLOW_VS, fsg_q);
    g_pg_bp = link(GLOW_VS, fsg_bp);
    g_pg_blur = link(GLOW_VS, fsg_blur);
    g_pg_shaft = link(GLOW_VS, fsg_shaft);
    g_pg_comp = link(GLOW_VS, fsg_comp);
    if (!g_pg_q || !g_pg_bp || !g_pg_blur || !g_pg_shaft || !g_pg_comp)
        return;
    static const int sz[7][2] = { { GL_W, GL_H }, { GL_W, GL_H }, { GL_W, GL_H }, { GL_W, GL_H },
                                  { GL_LW, GL_LH }, { GL_LW, GL_LH }, { GL_W, GL_H } };
    for (int i = 0; i < 7; i++) {
        make_tex(&g_gt[i], 13 + i, sz[i][0], sz[i][1], GL_RGBA8, GL_BGRA, 1);
        if (!make_fbo(&g_gf[i], g_gt[i], 0, sz[i][0], sz[i][1]))
            return;
    }
    g_glow_px = (u8 *)pVirtualAlloc(0, GL_W * GL_H * 4, 0x3000, 4);
    if (!g_glow_px)
        return;
    pglUseProgram(g_pg_q);
    pglUniform1i(pglGetUniformLocation(g_pg_q, "tex"), 0);
    pglUseProgram(g_pg_bp);
    pglUniform1i(pglGetUniformLocation(g_pg_bp, "q"), 13);
    pglUniform1i(pglGetUniformLocation(g_pg_bp, "txtMask"), 8);
    ugp_txt = pglGetUniformLocation(g_pg_bp, "useTxt");
    pglUseProgram(g_pg_blur);
    ugb_src = pglGetUniformLocation(g_pg_blur, "src");
    ugb_step = pglGetUniformLocation(g_pg_blur, "stp");
    ugb_out = pglGetUniformLocation(g_pg_blur, "outSize");
    pglUseProgram(g_pg_shaft);
    pglUniform1i(pglGetUniformLocation(g_pg_shaft, "bp"), 14);
    ugs_l = pglGetUniformLocation(g_pg_shaft, "lights");
    ugs_n = pglGetUniformLocation(g_pg_shaft, "nLights");
    pglUseProgram(g_pg_comp);
    pglUniform1i(pglGetUniformLocation(g_pg_comp, "g1"), 16);
    pglUniform1i(pglGetUniformLocation(g_pg_comp, "g2"), 18);
    pglUniform1i(pglGetUniformLocation(g_pg_comp, "sh"), 19);
    ugc_k = pglGetUniformLocation(g_pg_comp, "k");
    pglUseProgram(g_prog);
    pglActiveTexture(GL_TEXTURE0);
    pglBindTexture(GL_TEXTURE_2D, g_tex);
    g_glow_ok = 1;
}

/* The brightest few spots of the bright pass (read back, 160x108), for the rays. */
static void glow_lights(void)
{
    enum { B = 8, BW = GL_W / B, BH = (GL_H + B - 1) / B };
    static int sum[BW * BH];
    pglReadPixels(0, 0, GL_W, GL_H, GL_BGRA, GL_UNSIGNED_BYTE, g_glow_px);
    for (int i = 0; i < BW * BH; i++)
        sum[i] = 0;
    for (int y = 0; y < GL_H; y++)
        for (int x = 0; x < GL_W; x++)
            sum[(y / B) * BW + x / B] += g_glow_px[(y * GL_W + x) * 4 + 3];
    g_nlights = 0;
    while (g_nlights < GL_MAXL) {
        int best = -1, bv = 6 * 255;            /* at least ~6 fully lit texels */
        for (int i = 0; i < BW * BH; i++)
            if (sum[i] > bv) { bv = sum[i]; best = i; }
        if (best < 0)
            break;
        int bx = best % BW, by = best / BW;
        float sx = 0, sy = 0, sw = 0;
        for (int y = (by - 1) * B; y < (by + 2) * B; y++)
            for (int x = (bx - 1) * B; x < (bx + 2) * B; x++) {
                if (x < 0 || y < 0 || x >= GL_W || y >= GL_H)
                    continue;
                float w = g_glow_px[(y * GL_W + x) * 4 + 3];
                sx += w * (x + 0.5f); sy += w * (y + 0.5f); sw += w;
            }
        float *l = g_lights + g_nlights * 3;
        l[0] = sx / sw / GL_W;
        l[1] = sy / sw / GL_H;
        l[2] = bv > 40 * 255 ? 1.0f : bv / (40.0f * 255.0f);
        g_nlights++;
        for (int y = by - 2; y <= by + 2; y++)  /* not the same light again */
            for (int x = bx - 2; x <= bx + 2; x++)
                if (x >= 0 && y >= 0 && x < BW && y < BH)
                    sum[y * BW + x] = 0;
    }
}

static void glow_pass(int i, int w, int h)
{
    pglBindFramebuffer(GL_FRAMEBUFFER, g_gf[i]);
    pglViewport(0, 0, w, h);
    fullscreen_quad();
}

static void glow_blur(int src, int dst, int w, int h, float sx, float sy)
{
    pglUniform1i(ugb_src, 13 + src);
    pglUniform2f(ugb_step, sx, sy);
    pglUniform2f(ugb_out, (float)w, (float)h);
    glow_pass(dst, w, h);
}

/* After the picture is drawn: viewport rectangle (x, y, w, h) of the picture. */
static void glow_draw(int x, int y, int w, int h, int usetxt)
{
    if (!g_glow_ok || !g_glow_on || !g_bg_ok || g_mode == 2)
        return;
    pglUseProgram(g_pg_q);
    glow_pass(0, GL_W, GL_H);
    pglUseProgram(g_pg_bp);
    pglUniform1i(ugp_txt, usetxt && txt_active());
    glow_pass(1, GL_W, GL_H);
    glow_lights();
    pglUseProgram(g_pg_blur);
    glow_blur(1, 2, GL_W, GL_H, 1.5f / GL_W, 0.0f);         /* tight halo */
    glow_blur(2, 3, GL_W, GL_H, 0.0f, 1.5f / GL_H);
    glow_blur(3, 4, GL_LW, GL_LH, 4.0f / GL_W, 0.0f);       /* wide halo */
    glow_blur(4, 5, GL_LW, GL_LH, 0.0f, 1.5f / GL_LH);
    pglUseProgram(g_pg_shaft);
    pglUniform3fv(ugs_l, GL_MAXL, g_lights);
    pglUniform1i(ugs_n, g_nlights);
    glow_pass(6, GL_W, GL_H);

    pglBindFramebuffer(GL_FRAMEBUFFER, 0);
    pglViewport(x, y, w, h);
    pglUseProgram(g_pg_comp);
    pglUniform4f(ugc_k, (float)x, (float)y, (float)w, (float)h);
    pglEnable(GL_BLEND);
    pglBlendFunc(1 /* GL_ONE */, 0x0301 /* GL_ONE_MINUS_SRC_COLOR */);
    fullscreen_quad();
    pglDisable(GL_BLEND);
    pglUseProgram(g_prog);
    pglActiveTexture(GL_TEXTURE0);
}

static int gl_init(void)
{
    PFD pfd;
    u8 *z = (u8 *)&pfd;
    for (u32 i = 0; i < sizeof pfd; i++)
        z[i] = 0;
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = 0x4 | 0x20 | 0x1;          /* DRAW_TO_WINDOW | SUPPORT_OPENGL | DOUBLEBUFFER */
    pfd.iPixelType = 0;                       /* RGBA */
    pfd.cColorBits = 32;

    g_dc = pGetDC(GAME_HWND);
    if (!g_dc)
        return 0;
    int fmt = pChoosePixelFormat(g_dc, &pfd);
    if (!fmt || !pSetPixelFormat(g_dc, fmt, &pfd))
        return 0;
    void *ctx = pwglCreateContext(g_dc);
    if (!ctx || !pwglMakeCurrent(g_dc, ctx))
        return 0;
    if (!resolve_gl2())
        return 0;
    if (pwglSwapIntervalEXT)
        pwglSwapIntervalEXT(1);

    u32 vs = compile(GL_VERTEX_SHADER, vs_src), fs = compile(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs)
        return 0;
    g_prog = pglCreateProgram();
    pglAttachShader(g_prog, vs);
    pglAttachShader(g_prog, fs);
    pglLinkProgram(g_prog);
    int ok = 0;
    pglGetProgramiv(g_prog, GL_LINK_STATUS, &ok);
    if (!ok)
        return 0;
    pglUseProgram(g_prog);
    pglUniform1i(pglGetUniformLocation(g_prog, "tex"), 0);
    u_mode = pglGetUniformLocation(g_prog, "mode");
    u_src = pglGetUniformLocation(g_prog, "srcSize");
    u_out = pglGetUniformLocation(g_prog, "outSize");
    u_usebg = pglGetUniformLocation(g_prog, "useBg");
    u_use3d = pglGetUniformLocation(g_prog, "use3d");
    u_usetxt = pglGetUniformLocation(g_prog, "useTxt");
    pglUniform1i(pglGetUniformLocation(g_prog, "txtMask"), 8);
    pglUniform1i(pglGetUniformLocation(g_prog, "visTex"), 3);
    pglUniform1i(pglGetUniformLocation(g_prog, "hiChar"), 4);
    pglUniform1i(pglGetUniformLocation(g_prog, "lowTex"), 1);
    pglUniform1i(pglGetUniformLocation(g_prog, "hiTex"), 2);
    pglUniform2f(u_src, (float)SRC_W, (float)SRC_H);

    pglGenTextures(1, &g_tex);
    pglEnable(GL_TEXTURE_2D);
    pglBindTexture(GL_TEXTURE_2D, g_tex);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    pglPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    pglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SRC_W, SRC_H, 0, GL_BGRA, GL_UNSIGNED_BYTE, 0);
    pglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    return 1;
}

static void draw(void)
{
    RECT32 cr;
    PT32 org = { 0, 0 };
    pGetClientRect(GAME_HWND, &cr);
    pClientToScreen(GAME_HWND, &org);
    int cw = cr.right, ch = cr.bottom;
    int l = DEST_L - org.x, t = DEST_T - org.y, w = DEST_R - DEST_L, h = DEST_B - DEST_T;
    if (w <= 0 || h <= 0) { l = 0; t = 0; w = cw; h = ch; }
    int use3d = r3d_render(w, h);
    int usetxt = txt_mask();

    pglViewport(0, 0, cw, ch);
    pglClear(GL_COLOR_BUFFER_BIT);
    pglViewport(l, ch - t - h, w, h);
    pglUniform1i(u_mode, g_mode);
    pglUniform1i(u_usebg, g_hd_on && g_bg_ok);
    pglUniform1i(u_use3d, use3d);
    pglUniform1i(u_usetxt, usetxt);
    pglUniform2f(u_out, (float)w, (float)h);
    if (!(g_credits && usetxt && txt_active())) {  /* credits: only the HD letters on black */
        pglBegin(GL_QUADS);
        pglTexCoord2f(0.0f, 1.0f); pglVertex2f(-1.0f, -1.0f);
        pglTexCoord2f(1.0f, 1.0f); pglVertex2f(1.0f, -1.0f);
        pglTexCoord2f(1.0f, 0.0f); pglVertex2f(1.0f, 1.0f);
        pglTexCoord2f(0.0f, 0.0f); pglVertex2f(-1.0f, 1.0f);
        pglEnd();
    }
    if (usetxt && spr_active())
        spr_draw();
    if (usetxt && txt_active())
        txt_draw();
    glow_draw(l, ch - t - h, w, h, usetxt);
    pSwapBuffers(g_dc);
}

static u32 __stdcall render_thread(void *arg)
{
    (void)arg;
    if (!gl_init()) {
        g_state = -1;
        return 0;
    }
    hd_init();
    r3d_init();
    r3d_status();
    txt_init();
    txt_status();
    spr_init();
    spr_status();
    r3t_init();
    glow_init();
    g_state = 2;
    int last_mode = -1, last_hd = -1, last_r3d = -1, last_txt = -1, last_glow = -1, st_txt = -1, st_polys = -1, st_ff = -1, st_frames = 0;
    for (;;) {
        pWaitForSingleObject(g_event, 250);
        int fresh = 0;
        if (g_shared & NEWFLAG) {
            g_cons = __sync_lock_test_and_set(&g_shared, g_cons) & 3;
            pglTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SRC_W, SRC_H, GL_BGRA, GL_UNSIGNED_BYTE,
                             g_buf[g_cons]);
            int prev_bg = g_bg_cur;
            if (g_hd_ready && g_hd_on)
            {
                int m = identify_movie(g_buf[g_cons]);
                select_bg(m >= 0 ? MOVIE_ITEM + m : identify(g_buf[g_cons]));
            }
            if (g_r3d_ok) {
                if (g_bg_cur != prev_bg)
                    g_nlist = 0;            /* new scene: forget the old characters */
                r3d_take(g_r3slot[g_cons]);
                int ff = g_r3_foreign * 7 + g_r3_dropped * 13 + g_r3_mats + g_r3d_on * 1000;
                if (g_nlist / 50 != st_polys || ff != st_ff || ++st_frames >= 500) {
                    st_polys = g_nlist / 50;
                    st_ff = ff;
                    st_frames = 0;
                    r3d_status();
                }
            }
            if (g_txt_ok) {
                txt_take(g_txslot[g_cons], g_buf[g_cons]);
                int tf = g_ntl / 20 + g_tx_drop * 1000 + g_txt_on * 100000;
                if (tf != st_txt) {
                    st_txt = tf;
                    txt_status();
                }
            }
            if (g_spr_ok) {
                spr_take(g_spslot[g_cons], g_buf[g_cons]);
                if ((g_sp_frame & 127) == 0)
                    spr_status();
            }
            fresh = 1;
        }
        if (fresh || g_mode != last_mode || g_hd_on != last_hd || g_r3d_on != last_r3d || g_txt_on != last_txt ||
            g_glow_on != last_glow) {
            last_glow = g_glow_on;
            last_mode = g_mode;
            last_hd = g_hd_on;
            last_r3d = g_r3d_on;
            last_txt = g_txt_on;
            draw();
        }
    }
    return 0;
}

static void start(void)
{
    g_state = 1;
    if (!resolve_all()) {
        g_state = -1;
        return;
    }
    settings_open();
    for (int i = 0; i < 3; i++) {
        g_buf[i] = (u32 *)pVirtualAlloc(0, SRC_W * SRC_H * 4, 0x3000, 4);
        if (!g_buf[i]) { g_state = -1; return; }
    }
    g_lut = (u32 *)pVirtualAlloc(0, 65536 * 4, 0x3000, 4);
    g_event = pCreateEventA(0, 0, 0, 0);
    if (!g_lut || !g_event) { g_state = -1; return; }
    g_prod = 0;
    g_shared = 1;
    g_cons = 2;
    u32 tid;
    if (!pCreateThread(0, 0, render_thread, 0, 0, &tid))
        g_state = -1;
}

/* ---- pixel conversion ---- */
static int mask_shift(u32 m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int mask_bits(u32 m) { int b = 0; while (m) { b += m & 1; m >>= 1; } return b; }

static u32 expand(u32 v, u32 mask)
{
    int s = mask_shift(mask), b = mask_bits(mask);
    if (!b) return 0;
    v = (v & mask) >> s;
    v <<= (8 - b);
    return v | (v >> b);      /* replicate high bits into the low bits */
}

static void build_lut(u32 rm, u32 gm, u32 bm)
{
    u32 key = rm ^ (gm << 1) ^ (bm << 2);
    if (g_lut_fmt == key && key)
        return;
    for (u32 p = 0; p < 65536; p++)
        g_lut[p] = 0xFF000000u | (expand(p, rm) << 16) | (expand(p, gm) << 8) | expand(p, bm);
    g_lut_fmt = key;
}

typedef struct { u32 size, flags, fourcc, bits, r, g, b, a; } DDPF;
typedef int (__stdcall *GetPixelFormat_t)(void *, DDPF *);

/* The game always draws 16-bit pixels.  With dolomite the back buffer's Lock()
 * may describe a 32-bit surface whose rows actually hold 16-bit pixels (dolomite
 * converts them in its own Blt), so ask the surfaces for a 16-bit format and
 * fall back to RGB565. */
static int pixel16_format(void *src, void *dst, u32 *rm, u32 *gm, u32 *bm)
{
    void *surf[2] = { src, dst };
    for (int i = 0; i < 2; i++) {
        DDPF pf = { sizeof(DDPF), 0, 0, 0, 0, 0, 0, 0 };
        if (surf[i] && ((GetPixelFormat_t)(*(void ***)surf[i])[0x54 / 4])(surf[i], &pf) == 0 &&
            pf.bits == 16 && pf.r && pf.g && pf.b) {
            *rm = pf.r; *gm = pf.g; *bm = pf.b;
            return 1;
        }
    }
    *rm = 0xF800; *gm = 0x07E0; *bm = 0x001F;
    return 0;
}

static int convert(void *src, void *dst)
{
    DDSD d;
    u8 *z = (u8 *)&d;
    for (u32 i = 0; i < sizeof d; i++)
        z[i] = 0;
    d.dwSize = sizeof d;
    void **vt = *(void ***)src;
    if (((Lock_t)vt[0x64 / 4])(src, 0, &d, 0x1 | 0x10 /* WAIT | READONLY */, 0) != 0)
        return 0;
    int ok = 1;
    u32 *out = g_buf[g_prod];
    int w = d.dwWidth < SRC_W ? (int)d.dwWidth : SRC_W;
    int h = d.dwHeight < SRC_H ? (int)d.dwHeight : SRC_H;
    if (d.pfBits == 16 || d.pfBits == 32) {
        u32 rm, gm, bm;
        if (d.pfBits == 16 && d.pfR && d.pfG && d.pfB) {
            rm = d.pfR; gm = d.pfG; bm = d.pfB;
        } else {
            pixel16_format(src, dst, &rm, &gm, &bm);
        }
        build_lut(rm, gm, bm);
        for (int y = 0; y < h; y++) {
            const u16 *row = (const u16 *)((const u8 *)d.lpSurface + y * d.lPitch);
            u32 *o = out + y * SRC_W;
            for (int x = 0; x < w; x++)
                o[x] = g_lut[row[x]];
        }
    } else {
        ok = 0;
    }
    ((Unlock_t)vt[0x80 / 4])(src, 0);
    return ok;
}

/* ---- credits screen after the GT Interactive logo ----
 * The title scene shows three full-screen pictures: GT Interactive, Perfect
 * Entertainment and TWG.  When the GT logo (image handle GT_LOGO, recorded by
 * noirsprite.c) gives way to the next picture, gfx_present first shows a black
 * frame with our credits for 3 seconds (Esc skips) and then carries on.  The
 * letters come from the game's own menu font (handle at 0x5C265C), decoded from
 * memory, and are handed to the HD text path like letters the game drew. */
#define GT_LOGO 0x0A32CC18u
#define CR_MAXPX 24000
static int g_cr_state;              /* 0 before the GT logo, 1 during it, 2 done */
static u32 g_cr_start;

static const char *const g_cr_lines[] = {
    "Enhancements and Windows 11",
    "compatibility by Chris King",
    "",
    "built on foundational work",
    "from Nathan Baggs",
};

static u32 lockmem(u32 handle)      /* the game's LockMem (Borland register call) */
{
    u32 r;
    __asm__ volatile("call *%1" : "=a"(r) : "r"(0x440F70), "a"(handle) : "ecx", "edx", "memory", "cc");
    return r;
}

typedef struct { u16 w, h; s16 ox, oy; const u16 *px; } CRGLYPH;

/* Tinsel 3 RLE: per row, u16 counts; bit 15 = run of one colour, else literals. */
static int cr_decode(u32 handle, CRGLYPH *g, u16 *out, int room)
{
    if (!handle || (handle >> 25) >= *(const u32 *)0x5B9E94)
        return 0;
    const u8 *img = (const u8 *)lockmem(handle);
    int w = *(const s16 *)img, h = *(const s16 *)(img + 2);
    if (w <= 0 || h <= 0 || w > TX_MAXDIM || h > TX_MAXDIM || w * h > room)
        return 0;
    const u16 *src = (const u16 *)lockmem(*(const u32 *)(img + 8));
    int rle = *(const s16 *)(img + 12);
    for (int y = 0; y < h; y++) {
        int x = 0;
        while (x < w) {
            if (!rle) { out[y * w + x++] = *src++; continue; }
            u16 n = *src++;
            if (n & 0x8000) {
                u16 v = *src++;
                for (n &= 0x7FFF; n-- && x < w;)
                    out[y * w + x++] = v;
            } else {
                while (n-- && x < w)
                    out[y * w + x++] = *src++;
            }
        }
    }
    g->w = (u16)w; g->h = (u16)h;
    g->ox = *(const s16 *)(img + 4); g->oy = *(const s16 *)(img + 6);
    g->px = out;
    return w * h;
}

/* Lay the lines out in the font, write the frame and the letter list. */
static int cr_build(u32 *frame, TXSLOT *slot)
{
    u8 *mem = (u8 *)pVirtualAlloc(0, CR_MAXPX * 2 + 128 * sizeof(CRGLYPH) + 128, 0x3000, 4);
    if (!mem)
        return 0;                                   /* (once per run; not freed) */
    u16 *pool = (u16 *)mem;
    CRGLYPH *gl = (CRGLYPH *)(mem + CR_MAXPX * 2);
    u8 *have = (u8 *)(gl + 128);
    u32 hfont = *(const u32 *)0x5C265C;
    if (!hfont || (hfont >> 25) >= *(const u32 *)0x5B9E94)
        return 0;
    const int *font = (const int *)lockmem(hfont);
    const u32 *defs = (const u32 *)(font + 12);
    int xsp = font[0], space = font[4] + 3, used = 0;
    for (int i = 0; i < SRC_W * SRC_H; i++)
        frame[i] = 0xFF000000u;
    if (slot)
        slot->n = slot->used = slot->dropped = 0;
    int nl = (int)(sizeof g_cr_lines / sizeof g_cr_lines[0]), pitch = 24;
    int y0 = (SRC_H - nl * pitch) / 2;
    for (int l = 0; l < nl; l++) {
        const char *s = g_cr_lines[l];
        int width = 0;
        for (int pass = 0; pass < 2; pass++) {
            int x = (SRC_W - width) / 2, pen = 0;
            for (const u8 *c = (const u8 *)s; *c; c++) {
                if (*c == ' ' || *c >= 128) { pen += space; continue; }
                if (!have[*c]) {
                    int n = cr_decode(defs[*c], &gl[*c], pool + used, CR_MAXPX - used);
                    have[*c] = n ? 1 : 2;
                    used += n;
                }
                if (have[*c] != 1) { pen += space; continue; }
                const CRGLYPH *g = &gl[*c];
                if (pass == 1) {
                    int gx = x + pen, gy = y0 + l * pitch - g->oy;
                    for (int j = 0; j < g->h; j++)
                        for (int i = 0; i < g->w; i++) {
                            u16 p = g->px[j * g->w + i];
                            int fx = gx + i, fy = gy + j;
                            if (p != 0xF81F && fx >= 0 && fy >= 0 && fx < SRC_W && fy < SRC_H)
                                frame[fy * SRC_W + fx] = g_lut[p];
                        }
                    u32 np = (u32)g->w * g->h;
                    if (slot && slot->n < TX_MAXG && slot->used + np <= TX_POOL) {
                        TXGLYPH *t = &slot->g[slot->n++];
                        t->x = (s16)gx; t->y = (s16)gy; t->w = g->w; t->h = g->h;
                        t->src = (u32)g->px; t->off = slot->used;
                        t->base = 0xF81F; t->colour = 0;
                        for (u32 k = 0; k < np; k++)
                            slot->px[slot->used + k] = g->px[k];
                        slot->used += np;
                    }
                }
                pen += g->w + xsp;
            }
            width = pen;
        }
    }
    return 1;
}

static void publish(void);

/* Called before each frame is presented: watch for the end of the GT logo. */
static void credits_check(void)
{
    if (g_cr_state == 2)
        return;
    u32 bg = spr_bg_handle;
    if (!g_cr_start)
        g_cr_start = pGetTickCount();
    if (bg == GT_LOGO) {
        g_cr_state = 1;
        return;
    }
    if (g_cr_state == 0) {
        if (pGetTickCount() - g_cr_start > 30000)
            g_cr_state = 2;                     /* no logo this time (e.g. -skip) */
        return;
    }
    if (!bg)
        return;
    g_cr_state = 2;                             /* the logo has gone: our turn */
    if (!cr_build(g_buf[g_prod], g_txt_ok && g_txt_on ? g_txslot[g_prod] : 0))
        return;
    if (g_spr_ok)
        g_spslot[g_prod]->n = 0;
    if (g_r3d_ok)
        g_r3slot[g_prod]->npolys = 0;
    g_credits = 1;
    publish();
    u32 t0 = pGetTickCount(), msg[7];
    int skip = 0;
    while (!skip && pGetTickCount() - t0 < 3000) {
        /* keyboard messages for this (the game's) thread: Esc skips; none reach the game */
        while (pPeekMessageA(msg, 0, 0x100 /* WM_KEYFIRST */, 0x109, 1 /* PM_REMOVE */))
            if (msg[1] == 0x100 /* WM_KEYDOWN */ && msg[2] == 0x1B)
                skip = 1;
        if ((pGetAsyncKeyState(0x1B) & 0x8000) && pGetForegroundWindow() == GAME_HWND)
            skip = 1;
        pSleep(10);
    }
    for (int i = 0; i < 100 && (pGetAsyncKeyState(0x1B) & 0x8000); i++)
        pSleep(10);                             /* until Esc is let go */
    while (pPeekMessageA(msg, 0, 0x100, 0x109, 1))
        ;
    g_credits = 0;
}

/* Hand the frame in g_buf[g_prod] (and its capture slots) to the render thread
 * and start capturing the next one. */
static void publish(void)
{
    g_prod = __sync_lock_test_and_set(&g_shared, g_prod | NEWFLAG) & 3;
    if (g_r3d_ok && g_r3d_on) {         /* 3D polygons drawn from now on go with the next frame */
        R3SLOT *s = g_r3slot[g_prod];
        s->npolys = s->nmats = s->dropped = s->foreign = 0;
        r3d_cur = s;
    } else {
        r3d_cur = 0;
    }
    if (g_txt_ok && g_txt_on) {         /* letters drawn from now on go with the next frame */
        TXSLOT *t = g_txslot[g_prod];
        t->n = t->used = t->dropped = 0;
        txt_cur = t;
    } else {
        txt_cur = 0;
    }
    if (g_spr_ok && g_hd_on) {          /* pictures drawn from now on go with the next frame */
        SPSLOT *t = g_spslot[g_prod];
        t->n = t->dropped = 0;
        spr_cur = t;
    } else {
        spr_cur = 0;
    }
    pSetEvent(g_event);
}

/* Called in place of primary->Blt(&dest, backbuffer, NULL, flags, fx). */
int __stdcall gfx_present(void *dst, void *drect, void *src, void *srect, u32 flags, void *fx)
{
    if (g_state == 0)
        start();
    if (g_state == 2)
        credits_check();
    if (g_state == 2 && src && convert(src, dst)) {
        if (g_spr_ok && spr_cur != g_spslot[g_prod])
            g_spslot[g_prod]->n = 0;        /* captured while HD art was off */
        if (g_txt_ok && txt_cur != g_txslot[g_prod])
            g_txslot[g_prod]->n = 0;        /* captured while HD text was off */
        if (g_r3d_ok && r3d_cur != g_r3slot[g_prod])
            g_r3slot[g_prod]->npolys = 0;   /* captured while 3D was off: nothing valid */
        publish();
        return 0;
    }
    void **vt = *(void ***)dst;
    return ((Blt_t)vt[0x14 / 4])(dst, drect, src, srect, flags, fx);
}

/* Main-thread housekeeping, called from the PeekMessage hook: F11 cycles filters. */
void gfx_poll(void)
{
    if (g_state != 2 || !pGetAsyncKeyState)
        return;
    int down = (pGetAsyncKeyState(0x7A) & 0x8000) != 0 && pGetForegroundWindow() == GAME_HWND;
    if (down && !g_prev_f11) {   /* F11: next filter, Shift+F11: HD text */
        if (pGetAsyncKeyState(0x10 /* VK_SHIFT */) & 0x8000)
            g_txt_on = !g_txt_on;
        else
            g_mode = (g_mode + 1) % NUM_FILTERS;
        settings_save();
        pSetEvent(g_event);
    }
    g_prev_f11 = down;

    int down12 = (pGetAsyncKeyState(0x7B) & 0x8000) != 0 && pGetForegroundWindow() == GAME_HWND;
    if (down12 && !g_prev_f12) {   /* F12: HD backgrounds, Shift+F12: HD 3D characters */
        if (pGetAsyncKeyState(0x10 /* VK_SHIFT */) & 0x8000)
            g_r3d_on = !g_r3d_on;
        else
            g_hd_on = !g_hd_on;
        settings_save();
        pSetEvent(g_event);
    }
    g_prev_f12 = down12;

    int down9 = (pGetAsyncKeyState(0x78) & 0x8000) != 0 && pGetForegroundWindow() == GAME_HWND;
    if (down9 && !g_prev_f9) {     /* F9: light glow and rays */
        g_glow_on = !g_glow_on;
        settings_save();
        pSetEvent(g_event);
    }
    g_prev_f9 = down9;
    menu_poll();
}
