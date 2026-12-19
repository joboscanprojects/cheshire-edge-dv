// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// EyeNet INT8 en C entero. Ver eyes_cls.h.
//
// Capa conv:  acc = sum(x_u8 * w_i8) + b_i32 ;  y = clamp((acc*M + 2^(sh-1)) >> sh, 0, 255)
// MaxPool 2x2 sobre uint8.  GAP: suma de uint8 -> requant escalar.  FC: acc_i32 * escala.
// Los datos van en orden CHW. Padding 1 con ceros (el cero de la entrada uint8 es 0).
// Con -DEYES_CVXIF las convoluciones usan el coprocesador edge_cvxif (dot8 / requant), ver abajo.
#include "eyes_cls.h"
#include "eyes_params.h"


#ifdef EYES_BUF_ADDR
// Buffers en DRAM a una direccion fija (en Cheshire no caben en la SPM). 36 KB en total.
#define buf_a   ((uint8_t *)(EYES_BUF_ADDR))            // 16 KB: salida conv (8 x 32 x 64)
#define buf_b   ((uint8_t *)(EYES_BUF_ADDR + 0x4000))   //  4 KB: salida pool (8 x 16 x 32)
#define buf_pad ((uint8_t *)(EYES_BUF_ADDR + 0x5000))   //  8 KB: entrada con borde (8 x 18 x 34)
#define buf_acc ((int32_t *)(EYES_BUF_ADDR + 0x7000))   //  8 KB: acumuladores (32 x 64)
#else
static uint8_t buf_a[8 * 32 * 64];   // salida conv (la mayor: 8 x 32 x 64)
static uint8_t buf_b[8 * 16 * 32];   // salida pool
static uint8_t buf_pad[8 * 18 * 34] __attribute__((aligned(8))); // entrada con borde (la mayor: l1, 8 x 18 x 34)
static int32_t buf_acc[32 * 64];     // acumuladores de un canal de salida (la mayor: l0)
#endif

int eyes_use_ref = 0;                // 1 = conv de referencia (lenta), para comparar
uint64_t (*eyes_clock)(void) = 0;    // si no es nulo, eyes_conv_cyc[] recibe los ciclos de cada conv
uint64_t eyes_conv_cyc[4];

// exp(x) sin libm: exp(x) = (1 + x/256 + ...)^256 por cuadrados (error < 0.1 % en |x| <= 20)
static float exp_approx(float x) {
    if (x > 20.0f) x = 20.0f;
    if (x < -20.0f) x = -20.0f;
    float y = x / 256.0f;
    float e = 1.0f + y * (1.0f + y * (0.5f + y * (1.0f / 6.0f)));
    for (int i = 0; i < 8; ++i) e *= e;
    return e;
}

static inline uint8_t requant(int64_t acc, int32_t m, uint8_t sh) {
    int64_t v = (acc * (int64_t)m + ((int64_t)1 << (sh - 1))) >> sh;  // >> aritmetico
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// x [C][H][W] -> y [O][H][W], 3x3, padding 1. Version de referencia (directa, lenta).
static void conv3x3_ref(const uint8_t *x, int C, int H, int W, const int8_t *w, const int32_t *b,
                    const int32_t *M, const uint8_t *SH, int O, uint8_t *y) {
    for (int o = 0; o < O; ++o) {
        const int8_t *wo = w + o * C * 9;
        for (int r = 0; r < H; ++r) {
            for (int c = 0; c < W; ++c) {
                int32_t acc = b[o];
                for (int ci = 0; ci < C; ++ci) {
                    const uint8_t *xc = x + ci * H * W;
                    const int8_t *k = wo + ci * 9;
                    for (int ky = 0; ky < 3; ++ky) {
                        int rr = r + ky - 1;
                        if ((unsigned)rr >= (unsigned)H) continue;
                        const uint8_t *row = xc + rr * W;
                        for (int kx = 0; kx < 3; ++kx) {
                            int cc = c + kx - 1;
                            if ((unsigned)cc >= (unsigned)W) continue;
                            acc += (int32_t)row[cc] * k[ky * 3 + kx];
                        }
                    }
                }
                y[(o * H + r) * W + c] = requant(acc, M[o], SH[o]);
            }
        }
    }
}

// Version optimizada, mismo resultado bit a bit:
//  - la entrada se copia una vez a un buffer con borde de ceros: sin comprobaciones de borde
//  - por canal de salida, los 9 pesos de cada canal de entrada van en registros y se recorre
//    la imagen con una ventana 3x3 deslizante: 3 cargas nuevas por pixel en vez de 9
//  - los acumuladores int32 de un canal de salida quedan en un buffer de 8 KB (cabe en L1)
static void conv3x3_fast(const uint8_t *x, int C, int H, int W, const int8_t *w, const int32_t *b,
                         const int32_t *M, const uint8_t *SH, int O, uint8_t *y) {
    const int PW = W + 2, PH = H + 2, PS = PH * PW;
    // copia con borde de ceros
    for (int ci = 0; ci < C; ++ci) {
        uint8_t *p = buf_pad + ci * PS;
        for (int c = 0; c < PW; ++c) p[c] = 0, p[(PH - 1) * PW + c] = 0;
        for (int r = 0; r < H; ++r) {
            uint8_t *d = p + (r + 1) * PW;
            const uint8_t *s = x + (ci * H + r) * W;
            d[0] = 0;
            d[W + 1] = 0;
            for (int c = 0; c < W; ++c) d[c + 1] = s[c];
        }
    }
    const int HW = H * W;
    for (int o = 0; o < O; ++o) {
        int32_t *acc = buf_acc;
        const int32_t bo = b[o];
        for (int i = 0; i < HW; ++i) acc[i] = bo;
        const int8_t *wo = w + o * C * 9;
        for (int ci = 0; ci < C; ++ci) {
            const int8_t *k = wo + ci * 9;
            const int32_t w0 = k[0], w1 = k[1], w2 = k[2];
            const int32_t w3 = k[3], w4 = k[4], w5 = k[5];
            const int32_t w6 = k[6], w7 = k[7], w8 = k[8];
            const uint8_t *p = buf_pad + ci * PS;
            for (int r = 0; r < H; ++r) {
                const uint8_t *r0 = p + r * PW, *r1 = r0 + PW, *r2 = r1 + PW;
                int32_t *ar = acc + r * W;
                int32_t a0 = r0[0], a1 = r0[1];
                int32_t b0 = r1[0], b1 = r1[1];
                int32_t c0 = r2[0], c1 = r2[1];
                for (int c = 0; c < W; ++c) {
                    int32_t a2 = r0[c + 2], b2 = r1[c + 2], c2 = r2[c + 2];
                    ar[c] += w0 * a0 + w1 * a1 + w2 * a2
                           + w3 * b0 + w4 * b1 + w5 * b2
                           + w6 * c0 + w7 * c1 + w8 * c2;
                    a0 = a1; a1 = a2;
                    b0 = b1; b1 = b2;
                    c0 = c1; c1 = c2;
                }
            }
        }
        const int32_t m = M[o];
        const uint8_t sh = SH[o];
        uint8_t *yo = y + o * HW;
        for (int i = 0; i < HW; ++i) yo[i] = requant(acc[i], m, sh);
    }
}

#ifdef EYES_CVXIF
// ------------------------------------------------------------- conv 3x3 con edge_cvxif (P3)
// Capas con C multiplo de 8 (l1..l3): la entrada se reordena a HWC con el borde de ceros ya
// incluido, y cada una de las 9 posiciones de la ventana es como una capa 1x1: C/8 dot8 con los
// 8 canales contiguos. Kernel segmentado a mano (cargas y dot8 volatile, orden fijo), 4 pixeles
// por vuelta, salida CHW empaquetada en un sw.
// Capa l0 (C = 1): ventana 3x3 en una palabra por columnas (8 valores) + una mul escalar,
// reutilizada en los 8 canales de salida (mismo metodo que la capa 0 del detector).
#include "edge_cvxif.h"

int eyes_use_cvxif = 1;
static uint64_t cls_wr[32 * 9 * 32 / 8];     // pesos reordenados [o][ky][kx][ci] (9 KB)
static uint64_t cls_rq[32];

static void cls_to_hwc_pad(const uint8_t *x, int C, int H, int W, uint64_t *xt) {
    const int K = C / 8, PW = W + 2, HW = H * W;
    for (int pr = 0; pr < H + 2; ++pr)
        for (int pc = 0; pc < PW; ++pc) {
            uint64_t *d = xt + (pr * PW + pc) * K;
            const int r = pr - 1, c = pc - 1;
            if ((unsigned)r >= (unsigned)H || (unsigned)c >= (unsigned)W) {
                for (int k = 0; k < K; ++k) d[k] = 0;
                continue;
            }
            const uint8_t *s = x + r * W + c;
            for (int k = 0; k < K; ++k) {
                const uint8_t *q = s + 8 * k * HW;
                d[k] = (uint64_t)q[0] | (uint64_t)q[HW] << 8 | (uint64_t)q[2 * HW] << 16 |
                       (uint64_t)q[3 * HW] << 24 | (uint64_t)q[4 * HW] << 32 |
                       (uint64_t)q[5 * HW] << 40 | (uint64_t)q[6 * HW] << 48 |
                       (uint64_t)q[7 * HW] << 56;
            }
        }
}

static inline __attribute__((always_inline)) void cls_conv_k(const uint64_t *xt, int H, int W,
        int O, const int32_t *b, uint8_t *y, const int K) {
    const int PW = W + 2;
    for (int o = 0; o < O; ++o) {
        const uint64_t *wo = cls_wr + o * 9 * K;
        const uint64_t rq = cls_rq[o];
        const int32_t bo = b[o];
        for (int r = 0; r < H; ++r) {
            for (int c = 0; c < W; c += 4) {
                int64_t acc[4] = {bo, bo, bo, bo};
#pragma GCC unroll 3
                for (int ky = 0; ky < 3; ++ky)
#pragma GCC unroll 3
                    for (int kx = 0; kx < 3; ++kx) {
                        const uint64_t *xp = xt + ((r + ky) * PW + c + kx) * K;
                        const uint64_t *wp = wo + (ky * 3 + kx) * K;
#pragma GCC unroll 4
                        for (int k = 0; k < K; ++k) {
                            // 5 cargas, luego 4 dot8 (>= 4 instrucciones tras su carga),
                            // luego 4 sumas (>= 3 instrucciones tras su dot8)
                            const uint64_t wk = EDGE_LD64(wp + k);
                            const uint64_t x0 = EDGE_LD64(xp + k), x1 = EDGE_LD64(xp + K + k);
                            const uint64_t x2 = EDGE_LD64(xp + 2 * K + k), x3 = EDGE_LD64(xp + 3 * K + k);
                            const int64_t d0 = EDGE_DOT8_V(x0, wk), d1 = EDGE_DOT8_V(x1, wk);
                            const int64_t d2 = EDGE_DOT8_V(x2, wk), d3 = EDGE_DOT8_V(x3, wk);
                            acc[0] += d0; acc[1] += d1; acc[2] += d2; acc[3] += d3;
                        }
                    }
                uint64_t q[4];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) q[j] = EDGE_REQUANT_W(acc[j], rq);
                *(uint32_t *)(y + (o * H + r) * W + c) = (uint32_t)(q[0] | q[1] << 8 | q[2] << 16 | q[3] << 24);
            }
        }
    }
}

static void cls_conv3x3_cvx(const uint8_t *x, int C, int H, int W, const int8_t *w,
                            const int32_t *b, const int32_t *M, const uint8_t *SH, int O, uint8_t *y) {
    const int K = C / 8;
    uint64_t *xt = (uint64_t *)buf_pad;
    uint8_t *wr = (uint8_t *)cls_wr;
    for (int o = 0; o < O; ++o) {                     // [o][ci][tap] -> [o][tap][ci]
        cls_rq[o] = EDGE_RQ_OPS(M[o], SH[o]);
        for (int t9 = 0; t9 < 9; ++t9)
            for (int ci = 0; ci < C; ++ci) wr[(o * 9 + t9) * C + ci] = (uint8_t)w[(o * C + ci) * 9 + t9];
    }
    cls_to_hwc_pad(x, C, H, W, xt);
    switch (K) {
        case 1: cls_conv_k(xt, H, W, O, b, y, 1); break;
        case 2: cls_conv_k(xt, H, W, O, b, y, 2); break;
        case 4: cls_conv_k(xt, H, W, O, b, y, 4); break;
    }
}

// l0: un canal de entrada. Ventana por columnas [a0 b0 c0 | a1 b1 c1 | a2 b2] + c2 escalar.
static inline uint64_t cls_col(const uint8_t *r0, const uint8_t *r1, const uint8_t *r2, int q) {
    return (uint64_t)r0[q] | (uint64_t)r1[q] << 8 | (uint64_t)r2[q] << 16;
}

static void cls_conv3x3_c1_cvx(const uint8_t *x, int H, int W, const int8_t *w, const int32_t *b,
                               const int32_t *M, const uint8_t *SH, int O, uint8_t *y) {
    const int PW = W + 2, HW = H * W;
    uint8_t *p = buf_pad;
    for (int c = 0; c < PW; ++c) p[c] = 0, p[(H + 1) * PW + c] = 0;
    for (int r = 0; r < H; ++r) {
        uint8_t *d = p + (r + 1) * PW;
        d[0] = 0;
        d[W + 1] = 0;
        for (int c = 0; c < W; ++c) d[c + 1] = x[r * W + c];
    }
    uint64_t wv[32];
    int32_t w8[32];
    for (int o = 0; o < O; ++o) {
        uint64_t v = 0;
        for (int j = 0; j < 8; ++j) v |= (uint64_t)(uint8_t)w[o * 9 + (j % 3) * 3 + j / 3] << (8 * j);
        wv[o] = v;
        w8[o] = w[o * 9 + 8];
        cls_rq[o] = EDGE_RQ_OPS(M[o], SH[o]);
    }
    for (int r = 0; r < H; ++r) {
        const uint8_t *r0 = p + r * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        for (int c = 0; c < W; c += 4) {
            uint64_t v[4];
            int32_t c2[4];
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) {
                const int q = c + j;
                v[j] = cls_col(r0, r1, r2, q) | cls_col(r0, r1, r2, q + 1) << 24 |
                       (uint64_t)r0[q + 2] << 48 | (uint64_t)r1[q + 2] << 56;
                c2[j] = r2[q + 2];
            }
            uint8_t *yp = y + r * W + c;
            for (int o = 0; o < O; ++o, yp += HW) {
                const uint64_t wo = wv[o], rq = cls_rq[o];
                const int32_t bo = b[o], k8 = w8[o];
                int64_t acc[4];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) acc[j] = EDGE_DOT8(v[j], wo);
                uint32_t pk = 0;
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) pk |= (uint32_t)EDGE_REQUANT(acc[j] + bo + k8 * c2[j], rq) << (8 * j);
                *(uint32_t *)yp = pk;
            }
        }
    }
}
#endif

static void conv3x3(const uint8_t *x, int C, int H, int W, const int8_t *w, const int32_t *b,
                    const int32_t *M, const uint8_t *SH, int O, uint8_t *y) {
    if (eyes_use_ref) conv3x3_ref(x, C, H, W, w, b, M, SH, O, y);
#ifdef EYES_CVXIF
    else if (eyes_use_cvxif && C == 1 && W % 4 == 0 && O <= 32)
        cls_conv3x3_c1_cvx(x, H, W, w, b, M, SH, O, y);
    else if (eyes_use_cvxif && (C == 8 || C == 16 || C == 32) && W % 4 == 0 && O <= 32)
        cls_conv3x3_cvx(x, C, H, W, w, b, M, SH, O, y);
#endif
    else conv3x3_fast(x, C, H, W, w, b, M, SH, O, y);
}

static void maxpool2(const uint8_t *x, int C, int H, int W, uint8_t *y) {
    int h = H / 2, w = W / 2;
    for (int ch = 0; ch < C; ++ch)
        for (int r = 0; r < h; ++r)
            for (int c = 0; c < w; ++c) {
                const uint8_t *p = x + (ch * H + 2 * r) * W + 2 * c;
                uint8_t m = p[0];
                if (p[1] > m) m = p[1];
                if (p[W] > m) m = p[W];
                if (p[W + 1] > m) m = p[W + 1];
                y[(ch * h + r) * w + c] = m;
            }
}

static uint32_t checksum(const uint8_t *a, int n) {
    uint32_t s = 0;
    for (int i = 0; i < n; ++i) s += (uint32_t)a[i] * (uint32_t)(i % 251 + 1);
    return s;
}

int eyes_cls_run(const uint8_t *in, float *p_close, eyes_trace_t *t) {
    // l0: 1 -> 8 @ 32x64, pool -> 16x32
    { uint64_t t0 = eyes_clock ? eyes_clock() : 0;
      conv3x3(in, 1, 32, 64, EYES_L0_W, EYES_L0_B, EYES_L0_M, EYES_L0_SH, 8, buf_a);
      if (eyes_clock) eyes_conv_cyc[0] = eyes_clock() - t0; }
    if (t) t->ck_conv[0] = checksum(buf_a, 8 * 32 * 64);
    maxpool2(buf_a, 8, 32, 64, buf_b);
    if (t) t->ck_pool[0] = checksum(buf_b, 8 * 16 * 32);
    // l1: 8 -> 16 @ 16x32, pool -> 8x16
    { uint64_t t0 = eyes_clock ? eyes_clock() : 0;
      conv3x3(buf_b, 8, 16, 32, EYES_L1_W, EYES_L1_B, EYES_L1_M, EYES_L1_SH, 16, buf_a);
      if (eyes_clock) eyes_conv_cyc[1] = eyes_clock() - t0; }
    if (t) t->ck_conv[1] = checksum(buf_a, 16 * 16 * 32);
    maxpool2(buf_a, 16, 16, 32, buf_b);
    if (t) t->ck_pool[1] = checksum(buf_b, 16 * 8 * 16);
    // l2: 16 -> 32 @ 8x16, pool -> 4x8
    { uint64_t t0 = eyes_clock ? eyes_clock() : 0;
      conv3x3(buf_b, 16, 8, 16, EYES_L2_W, EYES_L2_B, EYES_L2_M, EYES_L2_SH, 32, buf_a);
      if (eyes_clock) eyes_conv_cyc[2] = eyes_clock() - t0; }
    if (t) t->ck_conv[2] = checksum(buf_a, 32 * 8 * 16);
    maxpool2(buf_a, 32, 8, 16, buf_b);
    if (t) t->ck_pool[2] = checksum(buf_b, 32 * 4 * 8);
    // l3: 32 -> 32 @ 4x8
    { uint64_t t0 = eyes_clock ? eyes_clock() : 0;
      conv3x3(buf_b, 32, 4, 8, EYES_L3_W, EYES_L3_B, EYES_L3_M, EYES_L3_SH, 32, buf_a);
      if (eyes_clock) eyes_conv_cyc[3] = eyes_clock() - t0; }
    if (t) t->ck_conv[3] = checksum(buf_a, 32 * 4 * 8);

    // GAP: suma de 32 posiciones -> uint8
    uint8_t g[32];
    for (int ch = 0; ch < 32; ++ch) {
        int32_t s = 0;
        for (int i = 0; i < 32; ++i) s += buf_a[ch * 32 + i];
        g[ch] = requant(s, EYES_GAP_M, EYES_GAP_SH);
    }
    // FC 32 -> 2
    int32_t acc[EYES_NCLS];
    float logit[EYES_NCLS];
    for (int k = 0; k < EYES_NCLS; ++k) {
        int32_t s = EYES_FC_B[k];
        for (int i = 0; i < 32; ++i) s += (int32_t)g[i] * EYES_FC_W[k * 32 + i];
        acc[k] = s;
        logit[k] = (float)s * EYES_FC_SCALE[k];
    }
    if (t) {
        for (int i = 0; i < 32; ++i) t->gap[i] = g[i];
        for (int k = 0; k < EYES_NCLS; ++k) t->fc_acc[k] = acc[k];
    }
    int cls = logit[1] > logit[0] ? 1 : 0;
    if (p_close) *p_close = 1.0f / (1.0f + exp_approx(logit[0] - logit[1]));
    return cls;
}
