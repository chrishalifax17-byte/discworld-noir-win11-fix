/*
 * noir_extract - extract Discworld Noir's background images to PNG.
 *
 * Backgrounds are uncompressed 16-bit RGB565 pixel blocks referenced by
 * 16-byte IMAGE records in the LZSS-compressed scene (.scn) files:
 *   s16 width, u16 height, s16 anioffX, s16 anioffY,
 *   u32 hImgBits (file index << 25 | offset), s16 isRLE, s16 colorFlags
 * The LZSS decompressor is a port of ScummVM's engines/tinsel/noir/lzss.cpp.
 *
 * Usage: noir_extract <game dir> <out dir>
 * Writes <out>/<scene>_<offset>.png and <out>/backgrounds.json.
 * Build: gcc -O2 -o noir_extract noir_extract.c -lz
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define F_COMPRESSED 0x10000000u

static uint8_t *read_file(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(*len + 4);
    if (fread(buf, 1, *len, f) != (size_t)*len) { fclose(f); free(buf); return NULL; }
    memset(buf + *len, 0, 4);
    fclose(f);
    return buf;
}

static uint8_t *find_and_read(const char *dir, const char *name, long *len)
{
    static const char *subs[] = { "", "cd1/", "cd2/", "cd3/", "cd4/" };
    char path[1024];
    for (int i = 0; i < 5; i++) {
        snprintf(path, sizeof path, "%s/%s%s", dir, subs[i], name);
        uint8_t *b = read_file(path, len);
        if (b) return b;
    }
    return NULL;
}

static uint8_t hi(uint8_t b, int n) { return (b & (((1u << n) - 1) << (8 - n))) >> (8 - n); }
static uint8_t lo(uint8_t b, int n) { return b & ((1u << n) - 1); }

static long lzss(const uint8_t *data, long in_len, uint8_t *out, long out_cap)
{
    uint8_t dict[4096] = { 0 };
    int doff = 1, shift = 0;
    long off = 0, o = 0;
    while (off < in_len && o < out_cap) {
        uint8_t value = data[off];
        uint8_t mask = 0x80 >> shift++;
        int raw = value & mask;
        if (shift == 8) { shift = 0; off++; }
        int first = 8 - shift;
        if (!raw) {
            int last = 16 - 8 - first;
            unsigned b1 = lo(data[off], first), b2 = data[off + 1], b3 = hi(data[off + 2], last);
            unsigned lookup = (b1 << (8 + last)) | (b2 << last) | b3;
            int loff = (lookup >> 4) & 0xFFF;
            if (!loff) break;
            int run = (lookup & 0xF) + 2;
            for (int j = 0; j < run && o < out_cap; j++) {
                uint8_t c = dict[(loff + j) % 4096];
                out[o++] = c;
                dict[doff] = c;
                doff = (doff + 1) % 4096;
            }
            off += 2;
        } else {
            int last = 8 - first;
            uint8_t c = (lo(data[off], first) << last) | hi(data[off + 1], last);
            off++;
            out[o++] = c;
            dict[doff] = c;
            doff = (doff + 1) % 4096;
        }
    }
    return o;
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static void put_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
    uint8_t h[8];
    be32(h, len);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (len) fwrite(data, 1, len, f);
    uint32_t crc = crc32(0, (const uint8_t *)type, 4);
    crc = crc32(crc, data, len);
    be32(h, crc);
    fwrite(h, 1, 4, f);
}

static int write_png(const char *path, int w, int h, const uint8_t *rgb565)
{
    size_t raw_len = (size_t)h * (1 + (size_t)w * 3);
    uint8_t *raw = malloc(raw_len), *p = raw;
    for (int y = 0; y < h; y++) {
        *p++ = 0;
        const uint8_t *row = rgb565 + (size_t)y * w * 2;
        for (int x = 0; x < w; x++) {
            unsigned px = row[2 * x] | (row[2 * x + 1] << 8);
            unsigned r = (px >> 11) & 31, g = (px >> 5) & 63, b = px & 31;
            *p++ = (r << 3) | (r >> 2);
            *p++ = (g << 2) | (g >> 4);
            *p++ = (b << 3) | (b >> 2);
        }
    }
    uLongf zlen = compressBound(raw_len);
    uint8_t *z = malloc(zlen);
    compress2(z, &zlen, raw, raw_len, 6);
    FILE *f = fopen(path, "wb");
    if (!f) { free(raw); free(z); return 0; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13];
    be32(ihdr, w); be32(ihdr + 4, h);
    ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    put_chunk(f, "IHDR", ihdr, 13);
    put_chunk(f, "IDAT", z, (uint32_t)zlen);
    put_chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
    return 1;
}

/* RGBA PNG; 0xF81F (magenta) is transparent.  Transparent pixels get the
 * average colour of their opaque neighbours, spread outwards a few pixels, so
 * an upscaler that blends across the edge sees the picture's own colours there
 * rather than black (which would leave a dark rim). */
static int write_png_rgba(const char *path, int w, int h, const uint16_t *px)
{
    size_t n = (size_t)w * h;
    uint8_t *rgb = calloc(n, 3), *known = calloc(n, 1), *next = malloc(n);
    for (size_t i = 0; i < n; i++) {
        unsigned c = px[i];
        if (c == 0xF81F) continue;
        unsigned r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
        rgb[3 * i] = (r << 3) | (r >> 2);
        rgb[3 * i + 1] = (g << 2) | (g >> 4);
        rgb[3 * i + 2] = (b << 3) | (b >> 2);
        known[i] = 1;
    }
    for (int pass = 0; pass < 8; pass++) {
        memcpy(next, known, n);
        int changed = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                size_t i = (size_t)y * w + x;
                if (known[i]) continue;
                unsigned s[3] = { 0, 0, 0 }, cnt = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int xx = x + dx, yy = y + dy;
                        if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                        size_t j = (size_t)yy * w + xx;
                        if (!known[j]) continue;
                        for (int k = 0; k < 3; k++) s[k] += rgb[3 * j + k];
                        cnt++;
                    }
                if (!cnt) continue;
                for (int k = 0; k < 3; k++) rgb[3 * i + k] = (uint8_t)(s[k] / cnt);
                next[i] = 1;
                changed = 1;
            }
        memcpy(known, next, n);
        if (!changed) break;
    }
    size_t raw_len = (size_t)h * (1 + (size_t)w * 4);
    uint8_t *raw = malloc(raw_len), *p = raw;
    for (int y = 0; y < h; y++) {
        *p++ = 0;
        for (int x = 0; x < w; x++) {
            size_t i = (size_t)y * w + x;
            *p++ = rgb[3 * i];
            *p++ = rgb[3 * i + 1];
            *p++ = rgb[3 * i + 2];
            *p++ = px[i] == 0xF81F ? 0 : 255;
        }
    }
    free(rgb);
    free(known);
    free(next);
    uLongf zlen = compressBound(raw_len);
    uint8_t *z = malloc(zlen);
    compress2(z, &zlen, raw, raw_len, 6);
    FILE *f = fopen(path, "wb");
    if (!f) { free(raw); free(z); return 0; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13];
    be32(ihdr, w); be32(ihdr + 4, h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    put_chunk(f, "IHDR", ihdr, 13);
    put_chunk(f, "IDAT", z, (uint32_t)zlen);
    put_chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
    return 1;
}

/* Decode a Tinsel 3 image (ScummVM t3WrtNonZero): RLE rows are a sequence of
 * u16 counts; bit 15 set = run of one colour, else that many literal pixels.
 * Returns 0 if the data doesn't decode exactly (not a real image). */
static int decode_image(const uint8_t *data, long dlen, uint32_t pix, int w, int h, int rle, uint16_t *out)
{
    const uint8_t *p = data + pix, *end = data + dlen;
    if (!rle) {
        if ((long)pix + (long)w * h * 2 > dlen) return 0;
        memcpy(out, p, (size_t)w * h * 2);
        return 1;
    }
    for (int y = 0; y < h; y++) {
        int x = 0;
        while (x < w) {
            if (p + 2 > end) return 0;
            unsigned n = p[0] | (p[1] << 8);
            p += 2;
            if (n & 0x8000) {
                n &= 0x7FFF;
                if (!n || x + (int)n > w || p + 2 > end) return 0;
                unsigned c = p[0] | (p[1] << 8);
                p += 2;
                for (unsigned i = 0; i < n; i++) out[y * w + x++] = (uint16_t)c;
            } else {
                if (!n || x + (int)n > w || p + 2 * n > end) return 0;
                for (unsigned i = 0; i < n; i++, p += 2) out[y * w + x++] = (uint16_t)(p[0] | (p[1] << 8));
            }
        }
    }
    return 1;
}

static uint8_t *load_entry(const char *dir, const uint8_t *index, int idx, long *dlen, char *name)
{
    memset(name, 0, 13);
    memcpy(name, index + idx * 24, 12);
    uint32_t size, flags2;
    memcpy(&size, index + idx * 24 + 12, 4);
    memcpy(&flags2, index + idx * 24 + 20, 4);
    long flen;
    uint8_t *file = find_and_read(dir, name, &flen);
    if (!file) return NULL;
    if (!(flags2 & F_COMPRESSED)) { *dlen = flen; return file; }
    uint8_t *data = calloc(size + 16, 1);
    *dlen = lzss(file, flen, data, size);
    free(file);
    return data;
}

/* --sprites: every other image (menus, icons, objects, cursor, 2D animation)
 * as RGBA PNG named by its handle, plus sprites.json. */
static int extract_sprites(const char *dir, const char *out, const uint8_t *index, int nfiles)
{
    char jpath[1024];
    snprintf(jpath, sizeof jpath, "%s/sprites.json", out);
    FILE *json = fopen(jpath, "w");
    if (!json) { fprintf(stderr, "cannot write %s\n", jpath); return 1; }
    fprintf(json, "[\n");
    int total = 0;
    uint16_t *px = malloc(640 * 480 * 2);
    for (int idx = 0; idx < nfiles; idx++) {
        char name[13];
        long dlen;
        uint8_t *data = load_entry(dir, index, idx, &dlen, name);
        if (!data) continue;
        int n = 0, cap = 4096, nseen = 0;
        uint32_t *seen = malloc(cap * 4);
        for (long off = 0; off + 16 <= dlen; off += 2) {
            int16_t w, rle; uint16_t h; uint32_t bits;
            memcpy(&w, data + off, 2); memcpy(&h, data + off + 2, 2);
            memcpy(&bits, data + off + 8, 4); memcpy(&rle, data + off + 12, 2);
            if ((rle != 0 && rle != 1) || w < 2 || w > 640 || h < 2 || h > 480)
                continue;
            if (!rle && w == 640 && (h == 432 || h == 480))
                continue;                       /* backgrounds: done by the default mode */
            if ((int)(bits >> 25) != idx)
                continue;
            uint32_t pix = bits & 0x01FFFFFF;
            if ((long)pix >= dlen)
                continue;
            int dup = 0;
            for (int s = 0; s < nseen && !dup; s++) dup = seen[s] == bits;
            if (dup) continue;
            if (!decode_image(data, dlen, pix, w, h, rle, px))
                continue;
            if (nseen == cap) { cap *= 2; seen = realloc(seen, cap * 4); }
            seen[nseen++] = bits;
            char fname[64], path[1100];
            snprintf(fname, sizeof fname, "%08x.png", bits);
            snprintf(path, sizeof path, "%s/%s", out, fname);
            write_png_rgba(path, w, h, px);
            fprintf(json, "%s {\"file\": \"%s\", \"source\": \"%s\", \"handle\": \"0x%08x\", "
                          "\"width\": %d, \"height\": %d, \"rle\": %d}",
                    total ? ",\n" : "", fname, name, bits, w, h, rle);
            n++;
            total++;
        }
        if (n) printf("  %s: %d image(s)\n", name, n);
        free(seen);
        free(data);
    }
    free(px);
    fprintf(json, "\n]\n");
    fclose(json);
    printf("%d images written to %s\n", total, out);
    return 0;
}

int main(int argc, char **argv)
{
    int sprites = argc == 4 && !strcmp(argv[1], "--sprites");
    if (argc != 3 && !sprites) {
        fprintf(stderr, "usage: noir_extract [--sprites] <game dir> <out dir>\n");
        return 1;
    }
    const char *dir = argv[argc - 2], *out = argv[argc - 1];
    if (sprites) {
        long ilen;
        uint8_t *index = find_and_read(dir, "index", &ilen);
        if (!index) { fprintf(stderr, "index not found in %s\n", dir); return 1; }
        return extract_sprites(dir, out, index, (int)(ilen / 24));
    }
    long ilen;
    uint8_t *index = find_and_read(dir, "index", &ilen);
    if (!index) { fprintf(stderr, "index not found in %s\n", dir); return 1; }
    int nfiles = (int)(ilen / 24);

    char jpath[1024];
    snprintf(jpath, sizeof jpath, "%s/backgrounds.json", out);
    FILE *json = fopen(jpath, "w");
    if (!json) { fprintf(stderr, "cannot write %s\n", jpath); return 1; }
    fprintf(json, "[\n");
    int total = 0;

    for (int idx = 0; idx < nfiles; idx++) {
        char name[13] = { 0 };
        memcpy(name, index + idx * 24, 12);
        uint32_t size, flags2;
        memcpy(&size, index + idx * 24 + 12, 4);
        memcpy(&flags2, index + idx * 24 + 20, 4);
        size_t nl = strlen(name);
        if (nl < 4 || strcmp(name + nl - 4, ".scn") != 0)
            continue;
        long flen;
        uint8_t *file = find_and_read(dir, name, &flen);
        if (!file) { printf("  %s: not found\n", name); continue; }
        uint8_t *data = file;
        long dlen = flen;
        if (flags2 & F_COMPRESSED) {
            data = calloc(size + 16, 1);
            dlen = lzss(file, flen, data, size);
            free(file);
        }
        char base[13];
        strcpy(base, name);
        base[nl - 4] = 0;
        int n = 0;
        uint32_t seen[512];
        int nseen = 0;
        for (long off = 0; off + 16 <= dlen; off += 2) {
            int16_t w, rle; uint16_t h; uint32_t bits;
            memcpy(&w, data + off, 2); memcpy(&h, data + off + 2, 2);
            memcpy(&bits, data + off + 8, 4); memcpy(&rle, data + off + 12, 2);
            /* Every real Noir background is screen-sized; other sizes found by
             * this scan are coincidental byte patterns. */
            if (rle != 0 || w != 640 || (h != 432 && h != 480))
                continue;
            if ((int)(bits >> 25) != idx)
                continue;
            uint32_t pix = bits & 0x01FFFFFF;
            if ((long)pix + (long)w * h * 2 > dlen)
                continue;
            int dup = 0;
            for (int s = 0; s < nseen; s++) if (seen[s] == bits) dup = 1;
            if (dup || nseen >= 512) continue;
            seen[nseen++] = bits;
            char fname[64], path[1100];
            snprintf(fname, sizeof fname, "%s_%07x.png", base, pix);
            snprintf(path, sizeof path, "%s/%s", out, fname);
            write_png(path, w, h, data + pix);
            fprintf(json, "%s {\"file\": \"%s\", \"scene\": \"%s\", \"handle\": \"0x%08x\", "
                          "\"width\": %d, \"height\": %d}",
                    total ? ",\n" : "", fname, base, bits, w, h);
            n++;
            total++;
        }
        printf("  %s: %d background(s)\n", name, n);
        free(data);
    }
    fprintf(json, "\n]\n");
    fclose(json);
    printf("%d backgrounds written to %s\n", total, out);
    return 0;
}
