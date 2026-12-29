// SPDX-License-Identifier: GPL-3.0-or-later
// The home screen's background of a title: make-background <picture.png of 3840x2160> <pic0.dds>. On any computer:
//   cc -O2 -I mhforever/third_party/stb ps5/tools/make-background.c -o make-background -lm
//   ./make-background background.png ps5/game/sce_sys/pic0.dds
//
// The home screen takes a background only as pic0.dds, 3840x2160 in BC7 with one level, and only when the title is registered; a
// pic0.png alone shows nothing (PS5_ArtSwap, README "Tested on the console"; its image_encode_bc7_dds writes this header, and
// PS5_Vulkan's pic0.dds has the same one).
//
// The encoder, from kWeights to encode_block, is PS5_ArtSwap's helper/src/bc7enc.c (github.com/griches/PS5_ArtSwap), unchanged:
//   Copyright (C) 2026 Gary Riches, GPL-3.0-or-later; after PS5 RetroArch's tools/make-title-art.py,
//   Copyright (C) 2026 Mihawk-99, GPL-3.0-or-later. Mode 6 only: 7 bits and a p-bit for each channel, 4-bit indices.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

enum { kWidth = 3840, kHeight = 2160, kBlocks = (kWidth / 4) * (kHeight / 4) };

static const int kWeights[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

/* 7 stored bits for a channel value with this p-bit */
static int quantise(float value, int p)
{
    const int q = (int)lroundf((value - (float)p) * 0.5f);
    return q < 0 ? 0 : q > 127 ? 127 : q;
}

typedef struct {
    int q[2][4]; /* endpoints, 7 bits a channel */
    int p[2];    /* p-bits */
    int idx[16];
    long err;
} block_fit_t;

/* The best index of each pixel for the endpoints in fit, and the error */
static void choose(const int px[16][4], block_fit_t *fit)
{
    int e0[4], e1[4], pal[16][4];
    for (int c = 0; c < 4; c++) {
        e0[c] = fit->q[0][c] * 2 + fit->p[0];
        e1[c] = fit->q[1][c] * 2 + fit->p[1];
    }
    for (int i = 0; i < 16; i++)
        for (int c = 0; c < 4; c++)
            pal[i][c] = ((64 - kWeights[i]) * e0[c] + kWeights[i] * e1[c] + 32) >> 6;
    fit->err = 0;
    for (int k = 0; k < 16; k++) {
        long best = 0x7fffffff;
        int best_i = 0;
        for (int i = 0; i < 16; i++) {
            long d = 0;
            for (int c = 0; c < 4; c++) {
                const int diff = px[k][c] - pal[i][c];
                d += diff * diff;
            }
            if (d < best) {
                best = d;
                best_i = i;
            }
        }
        fit->idx[k] = best_i;
        fit->err += best;
    }
}

static void set_endpoints(block_fit_t *fit, const float e0[4], const float e1[4], int p0, int p1)
{
    fit->p[0] = p0;
    fit->p[1] = p1;
    for (int c = 0; c < 4; c++) {
        fit->q[0][c] = quantise(e0[c], p0);
        fit->q[1][c] = quantise(e1[c], p1);
    }
}

static void encode_block(const int px[16][4], uint8_t out[16])
{
    float mean[4] = {0, 0, 0, 0};
    for (int k = 0; k < 16; k++)
        for (int c = 0; c < 4; c++)
            mean[c] += (float)px[k][c];
    for (int c = 0; c < 4; c++)
        mean[c] /= 16.0f;
    float cov[4][4] = {{0}};
    for (int k = 0; k < 16; k++)
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                cov[i][j] += ((float)px[k][i] - mean[i]) * ((float)px[k][j] - mean[j]);
    float axis[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    for (int iter = 0; iter < 8; iter++) {
        float next[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                next[i] += cov[i][j] * axis[j];
        const float norm = sqrtf(next[0] * next[0] + next[1] * next[1] + next[2] * next[2] + next[3] * next[3]);
        if (norm < 1e-9f)
            break;
        for (int i = 0; i < 4; i++)
            axis[i] = next[i] / norm;
    }
    float lo = 1e30f, hi = -1e30f;
    for (int k = 0; k < 16; k++) {
        float t = 0.0f;
        for (int c = 0; c < 4; c++)
            t += ((float)px[k][c] - mean[c]) * axis[c];
        lo = fminf(lo, t);
        hi = fmaxf(hi, t);
    }
    float e0[4], e1[4];
    for (int c = 0; c < 4; c++) {
        e0[c] = mean[c] + lo * axis[c];
        e1[c] = mean[c] + hi * axis[c];
    }

    block_fit_t best;
    memset(&best, 0, sizeof(best));
    best.err = 0x7fffffff;
    static const int pbits[2][2] = {{1, 1}, {0, 0}};
    for (int pb = 0; pb < 2; pb++) {
        block_fit_t fit;
        set_endpoints(&fit, e0, e1, pbits[pb][0], pbits[pb][1]);
        choose(px, &fit);
        if (fit.err < best.err)
            best = fit;
        /* one least-squares refit of the endpoints to these indices */
        float a = 0, b = 0, cc = 0, d0[4] = {0}, d1[4] = {0};
        for (int k = 0; k < 16; k++) {
            const float w = (float)kWeights[fit.idx[k]] / 64.0f;
            a += (1 - w) * (1 - w);
            b += (1 - w) * w;
            cc += w * w;
            for (int c = 0; c < 4; c++) {
                d0[c] += (1 - w) * (float)px[k][c];
                d1[c] += w * (float)px[k][c];
            }
        }
        const float det = a * cc - b * b;
        if (fabsf(det) > 1e-6f) {
            float r0[4], r1[4];
            for (int c = 0; c < 4; c++) {
                r0[c] = (cc * d0[c] - b * d1[c]) / det;
                r1[c] = (a * d1[c] - b * d0[c]) / det;
            }
            block_fit_t refit;
            set_endpoints(&refit, r0, r1, pbits[pb][0], pbits[pb][1]);
            choose(px, &refit);
            if (refit.err < best.err)
                best = refit;
        }
    }

    /* the first index is stored in 3 bits: swap the ends when it needs 4 */
    if (best.idx[0] >= 8) {
        for (int c = 0; c < 4; c++) {
            const int t = best.q[0][c];
            best.q[0][c] = best.q[1][c];
            best.q[1][c] = t;
        }
        const int t = best.p[0];
        best.p[0] = best.p[1];
        best.p[1] = t;
        for (int k = 0; k < 16; k++)
            best.idx[k] = 15 - best.idx[k];
    }

    uint64_t lo_bits = 1ull << 6, hi_bits = 0; /* mode 6 */
    int pos = 7;
#define PUT(value, bits)                                                                          \
    do {                                                                                          \
        for (int bit = 0; bit < (bits); bit++, pos++) {                                           \
            const uint64_t v = (uint64_t)(((value) >> bit) & 1);                                  \
            if (pos < 64)                                                                         \
                lo_bits |= v << pos;                                                              \
            else                                                                                  \
                hi_bits |= v << (pos - 64);                                                       \
        }                                                                                         \
    } while (0)
    for (int c = 0; c < 4; c++) {
        PUT(best.q[0][c], 7);
        PUT(best.q[1][c], 7);
    }
    PUT(best.p[0], 1);
    PUT(best.p[1], 1);
    PUT(best.idx[0], 3);
    for (int k = 1; k < 16; k++)
        PUT(best.idx[k], 4);
#undef PUT
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(lo_bits >> (i * 8));
        out[8 + i] = (uint8_t)(hi_bits >> (i * 8));
    }
}

int main(int argc, char **argv) {
    if (argc != 3) return fprintf(stderr, "make-background <picture.png of 3840x2160> <pic0.dds>\n"), 2;
    int w = 0, h = 0, n = 0;
    uint8_t *rgba = stbi_load(argv[1], &w, &h, &n, 4);
    if (rgba == NULL || w != kWidth || h != kHeight) return fprintf(stderr, "%s: not a PNG of %dx%d\n", argv[1], kWidth, kHeight), 1;
    uint32_t header[37] = {0};
    memcpy(header, "DDS ", 4);
    header[1] = 124;            // the header's size
    header[2] = 0x000a1007;     // caps, height, width, pixel format, linear size, levels
    header[3] = kHeight;
    header[4] = kWidth;
    header[5] = kBlocks * 16;   // the level's bytes
    header[7] = 1;              // one level
    header[19] = 32;            // the pixel format's size
    header[20] = 0x4;           // a FourCC
    memcpy(&header[21], "DX10", 4);
    header[27] = 0x1000;        // a texture
    header[32] = 98;            // DXGI_FORMAT_BC7_UNORM
    header[33] = 3;             // 2D
    header[35] = 1;             // one picture
    uint8_t *blocks = malloc(kBlocks * 16);
    if (blocks == NULL) return 1;
    for (int b = 0; b < kBlocks; b++) {
        const int left = b % (kWidth / 4) * 4, top = b / (kWidth / 4) * 4;
        int px[16][4];
        for (int k = 0; k < 16; k++) {
            const uint8_t *p = rgba + ((size_t)(top + k / 4) * kWidth + left + k % 4) * 4;
            for (int c = 0; c < 4; c++) px[k][c] = p[c];
        }
        encode_block(px, blocks + (size_t)b * 16);
    }
    FILE *out = fopen(argv[2], "wb");
    if (out == NULL) return perror(argv[2]), 1;
    const int written = fwrite(header, sizeof header, 1, out) == 1 && fwrite(blocks, kBlocks * 16, 1, out) == 1;
    if (fclose(out) != 0 || !written) return fprintf(stderr, "%s: not written\n", argv[2]), 1;
    return 0;
}
