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

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: noir_extract <game dir> <out dir>\n");
        return 1;
    }
    const char *dir = argv[1], *out = argv[2];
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
