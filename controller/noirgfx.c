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

#define NEWFLAG 4u

static int resolve_all(void)
{
#define R(dll, f) if (!(p##f = (f##_t)ext_proc(dll, #f))) return 0
    R("kernel32.dll", CreateThread); R("kernel32.dll", CreateEventA);
    R("kernel32.dll", SetEvent); R("kernel32.dll", WaitForSingleObject);
    R("kernel32.dll", VirtualAlloc);
    R("user32.dll", GetDC); R("user32.dll", GetClientRect); R("user32.dll", ClientToScreen);
    R("user32.dll", GetAsyncKeyState); R("user32.dll", GetForegroundWindow);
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
    }
}

static void settings_save(void)
{
    u32 v = (u32)g_mode, hd = g_hd_on ? 1 : 0;
    if (g_hkey) {
        pRegSetValueExA(g_hkey, "Filter", 0, 4 /* REG_DWORD */, &v, 4);
        pRegSetValueExA(g_hkey, "HDBackgrounds", 0, 4, &hd, 4);
    }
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
static int u_mode, u_src, u_out, u_usebg;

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

    pglViewport(0, 0, cw, ch);
    pglClear(GL_COLOR_BUFFER_BIT);
    pglViewport(l, ch - t - h, w, h);
    pglUniform1i(u_mode, g_mode);
    pglUniform1i(u_usebg, g_hd_on && g_bg_ok);
    pglUniform2f(u_out, (float)w, (float)h);
    pglBegin(GL_QUADS);
    pglTexCoord2f(0.0f, 1.0f); pglVertex2f(-1.0f, -1.0f);
    pglTexCoord2f(1.0f, 1.0f); pglVertex2f(1.0f, -1.0f);
    pglTexCoord2f(1.0f, 0.0f); pglVertex2f(1.0f, 1.0f);
    pglTexCoord2f(0.0f, 0.0f); pglVertex2f(-1.0f, 1.0f);
    pglEnd();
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
    g_state = 2;
    int last_mode = -1, last_hd = -1;
    for (;;) {
        pWaitForSingleObject(g_event, 250);
        int fresh = 0;
        if (g_shared & NEWFLAG) {
            g_cons = __sync_lock_test_and_set(&g_shared, g_cons) & 3;
            pglTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SRC_W, SRC_H, GL_BGRA, GL_UNSIGNED_BYTE,
                             g_buf[g_cons]);
            if (g_hd_ready && g_hd_on)
            {
                int m = identify_movie(g_buf[g_cons]);
                select_bg(m >= 0 ? MOVIE_ITEM + m : identify(g_buf[g_cons]));
            }
            fresh = 1;
        }
        if (fresh || g_mode != last_mode || g_hd_on != last_hd) {
            last_mode = g_mode;
            last_hd = g_hd_on;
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

/* Called in place of primary->Blt(&dest, backbuffer, NULL, flags, fx). */
int __stdcall gfx_present(void *dst, void *drect, void *src, void *srect, u32 flags, void *fx)
{
    if (g_state == 0)
        start();
    if (g_state == 2 && src && convert(src, dst)) {
        g_prod = __sync_lock_test_and_set(&g_shared, g_prod | NEWFLAG) & 3;
        pSetEvent(g_event);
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
    if (down && !g_prev_f11) {
        g_mode = (g_mode + 1) % NUM_FILTERS;
        settings_save();
        pSetEvent(g_event);
    }
    g_prev_f11 = down;

    int down12 = (pGetAsyncKeyState(0x7B) & 0x8000) != 0 && pGetForegroundWindow() == GAME_HWND;
    if (down12 && !g_prev_f12) {               /* F12: HD backgrounds on/off */
        g_hd_on = !g_hd_on;
        settings_save();
        pSetEvent(g_event);
    }
    g_prev_f12 = down12;
}
