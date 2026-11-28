/*
 * bmv_extract - decode Discworld Noir (Tinsel 3) BMV movies to PNG frames.
 *
 * Video decoding is a port of ScummVM's engines/tinsel/bmv.cpp
 * (BMVPlayer::t3PrepBMV / t3DoOperation / DecodeVLE and the packet walk in
 * DoBMVFrame).  Audio is skipped - the game plays it itself.
 *
 * Usage: bmv_extract <file.bmv> <out dir>
 * Writes <out>/<movie>_<frame>.png (frame numbers from 0, five digits) and
 * prints "<movie> <frames>".
 * Build: gcc -O2 -static -o bmv_extract bmv_extract.c -lz
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define W 640
#define H 432
#define CD_SLOT_NOP 0x00
#define CD_LE_FIN   0x01
#define BIT0        0x01
#define CD_XSCR     0x04
#define CD_CMAP     0x08
#define CD_CMND     0x10
#define CD_AUDIO    0x20
#define CD_EXTEND   0x40
#define CD_PRINT    0x80

enum { OP_DELTA, OP_RAW, OP_RUN, OP_COUNT };

static uint16_t pal[8192];
static uint8_t screen_buf[W * (H + 2) * 2];
static uint8_t *const screen = screen_buf + W * 2;   /* first line is off-screen */
static const uint8_t *screen_end = screen_buf + sizeof screen_buf;

static uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static uint32_t decode_vle(const uint8_t **src, uint32_t *has_hi, uint32_t *nib_hi)
{
    uint32_t length = 0;
    int shift = 0;
    *has_hi = 0;
    *nib_hi = 0;
    for (;;) {
        uint32_t b = **src;
        ++*src;
        length |= (b & 0x0F) << shift;
        shift += 2;
        if (b & 0x0C) {
            *nib_hi = b >> 4;
            *has_hi = 1;
            break;
        }
        b >>= 4;
        length |= (b & 0x0F) << shift;
        shift += 2;
        if (b & 0x0C)
            break;
    }
    return length;
}

static void do_op(int op, uint32_t len, const uint8_t **src, uint8_t **dst, int32_t delta)
{
    switch (op) {
    case OP_DELTA:
        for (uint32_t i = 0; i < len && *dst + 2 <= screen_end; i++) {
            const uint8_t *s = *dst + delta;
            if (s >= screen_buf && s + 2 <= screen_end) memcpy(*dst, s, 2);
            *dst += 2;
        }
        break;
    case OP_RAW:
        for (uint32_t i = 0; i < len && *dst + 2 <= screen_end; i++) {
            uint8_t b = **src;
            *src += 1;
            b += 1;
            b = ((b & 0x03) << 6) | (b >> 2);
            uint16_t c;
            if (b < 7) {
                c = pal[(b + 1) * 256 + **src];
                *src += 1;
            } else if (b == 7) {
                c = rd16(*src);
                *src += 2;
            } else {
                c = pal[b];
            }
            memcpy(*dst, &c, 2);
            *dst += 2;
        }
        break;
    case OP_RUN: {
        uint16_t v;
        memcpy(&v, *dst - 2, 2);
        for (uint32_t i = 0; i < len && *dst + 2 <= screen_end; i++) {
            memcpy(*dst, &v, 2);
            *dst += 2;
        }
        break;
    }
    }
}

#define NEXT_OP(op, nib) op = (op + 1 + ((nib) & 1)) % OP_COUNT

static void prep_frame(const uint8_t *src, uint32_t len, int32_t delta)
{
    if (!len) return;
    const uint8_t *end = src + len;
    uint8_t *dst = screen;

    uint32_t i = 8;
    for (;;) {
        uint32_t count, skip;
        uint8_t b = *src++;
        if (b < 0x90) {
            uint16_t w = rd16(src);
            src += 2;
            count = w & 0x0FFF;
            skip = (b << 4) | ((w & 0xF000) >> 12);
        } else {
            count = (b & 7) + 1;
            skip = (b >> 3) - 0x11;
        }
        for (uint32_t j = 0; j < count; j++) {
            if (i < 8192) pal[i] = rd16(src);
            src += 2;
            i++;
        }
        i += skip;
        if (!skip) break;
    }

    int op = OP_RUN;
    while (src < end) {
        uint8_t b = *src++;
        uint32_t lo = b & 0x0F, hi = b >> 4, length;
        if ((hi & 0x0C) == 0) {
            if ((lo & 0x0C) == 0) {
                uint32_t has_hi = 0;
                NEXT_OP(op, lo);
                length = (lo >> 1) + (hi << 1);
                length += decode_vle(&src, &has_hi, &hi) << 3;
                length -= 1;
                do_op(op, length, &src, &dst, delta);
                if (!has_hi) continue;
                if ((hi & 0x0C) != 0) {
                    NEXT_OP(op, hi);
                    do_op(op, (hi >> 1) - 1, &src, &dst, delta);
                    continue;
                }
            } else {
                NEXT_OP(op, lo);
                do_op(op, (lo >> 1) - 1, &src, &dst, delta);
            }
            while (src < end) {
                NEXT_OP(op, hi);
                length = hi >> 1;
                b = *src++;
                lo = b & 0x0F;
                hi = b >> 4;
                if ((lo & 0x0C) == 0) {
                    uint32_t has_hi = 0;
                    length += lo << 1;
                    length += hi << 3;
                    if ((hi & 0x0C) == 0)
                        length += decode_vle(&src, &has_hi, &hi) << 5;
                    length -= 1;
                    do_op(op, length, &src, &dst, delta);
                    if (!has_hi) break;
                } else {
                    length += (lo << 1) - 1;
                    do_op(op, length, &src, &dst, delta);
                }
                if ((hi & 0x0C) != 0) {
                    NEXT_OP(op, hi);
                    do_op(op, (hi >> 1) - 1, &src, &dst, delta);
                    break;
                }
            }
        } else if ((lo & 0x0C) == 0) {
            NEXT_OP(op, lo);
            do_op(op, (lo >> 1) + (hi << 1) - 1, &src, &dst, delta);
        } else {
            NEXT_OP(op, lo);
            do_op(op, (lo >> 1) - 1, &src, &dst, delta);
            NEXT_OP(op, hi);
            do_op(op, (hi >> 1) - 1, &src, &dst, delta);
        }
    }
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *t, const uint8_t *d, uint32_t n)
{
    uint8_t h[8];
    be32(h, n); memcpy(h + 4, t, 4); fwrite(h, 1, 8, f);
    if (n) fwrite(d, 1, n, f);
    uint32_t crc = crc32(crc32(0, (const uint8_t *)t, 4), d, n);
    be32(h, crc); fwrite(h, 1, 4, f);
}

static void write_png(const char *path)
{
    static uint8_t raw[H * (1 + W * 3)];
    uint8_t *p = raw;
    for (int y = 0; y < H; y++) {
        *p++ = 0;
        for (int x = 0; x < W; x++) {
            unsigned v = rd16(screen + (y * W + x) * 2);
            unsigned r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
            *p++ = (r << 3) | (r >> 2); *p++ = (g << 2) | (g >> 4); *p++ = (b << 3) | (b >> 2);
        }
    }
    static uint8_t z[H * (1 + W * 3) + 4096];
    uLongf zl = sizeof z;
    compress2(z, &zl, raw, sizeof raw, 1);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ih[13];
    be32(ih, W); be32(ih + 4, H); ih[8] = 8; ih[9] = 2; ih[10] = ih[11] = ih[12] = 0;
    chunk(f, "IHDR", ih, 13);
    chunk(f, "IDAT", z, (uint32_t)zl);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: bmv_extract <file.bmv> <out dir>\n"); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *file = malloc(n + 16);
    if (fread(file, 1, n, f) != (size_t)n) { fclose(f); return 1; }
    fclose(f);
    memset(file + n, 0, 16);

    uint32_t slot = rd32(file + 8);
    uint16_t audio_max = rd16(file + 22), audio_blob = rd16(file + 24);
    const uint8_t *data = file + 40;
    long dlen = n - 40;

    char movie[64];
    const char *base = strrchr(argv[1], '/');
    const char *b2 = strrchr(argv[1], '\\');
    if (!base || (b2 && b2 > base)) base = b2;
    base = base ? base + 1 : argv[1];
    snprintf(movie, sizeof movie, "%s", base);
    char *dot = strrchr(movie, '.');
    if (dot) *dot = 0;
    for (char *c = movie; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;

    /* <movie>.sig: per frame, 256 sample pixels (0xFFRRGGBB) on the same 16x16
     * grid the renderer uses (x = 20 + 40*i, y = 13 + 27*j). */
    char sigpath[1024];
    snprintf(sigpath, sizeof sigpath, "%s/%s.sig", argv[2], movie);
    FILE *sigf = fopen(sigpath, "wb");

    int frame = 0;
    long off = 0;
    while (off < dlen) {
        uint8_t t = data[off];
        if (t == CD_LE_FIN) break;
        if (t == CD_SLOT_NOP) {
            long next = (off / slot + (off % slot ? 1 : 0)) * slot;
            off = next > off ? next : off + 1;
            continue;
        }
        long length = rd32(data + off + 1) & 0x00FFFFFF;
        long g = off + 4;
        long glen = length;
        if (t & CD_AUDIO) {
            int asz = audio_max;
            if (t & CD_EXTEND) asz -= audio_blob;
            g += asz; glen -= asz;
        }
        if (t & CD_CMND) {
            int cl = (t & CD_PRINT) ? 8 : 10;
            g += cl; glen -= cl;
        }
        if (t & CD_CMAP) { g += 0x300; glen -= 0x300; }
        int32_t xscr;
        if (t & CD_XSCR) { xscr = (int16_t)rd16(data + g); g += 2; glen -= 2; }
        else if (t & BIT0) xscr = -W * 2;
        else xscr = 0;
        if (glen > 0 && g + glen <= dlen) {
            prep_frame(data + g, (uint32_t)glen, xscr);
            char path[1024];
            snprintf(path, sizeof path, "%s/%s_%05d.png", argv[2], movie, frame);
            write_png(path);
            if (sigf) {
                for (int j = 0; j < 16; j++)
                    for (int i = 0; i < 16; i++) {
                        unsigned v = rd16(screen + ((13 + 27 * j) * W + 20 + 40 * i) * 2);
                        unsigned r = (v >> 11) & 31, gg = (v >> 5) & 63, b = v & 31;
                        uint32_t s = 0xFF000000u | (((r << 3) | (r >> 2)) << 16) |
                                     (((gg << 2) | (gg >> 4)) << 8) | ((b << 3) | (b >> 2));
                        fwrite(&s, 4, 1, sigf);
                    }
            }
            frame++;
        }
        off += length + 4;
    }
    if (sigf) fclose(sigf);
    printf("%s %d\n", movie, frame);
    free(file);
    return 0;
}
