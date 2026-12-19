// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Detector EyeNet INT8 en C entero. Ver eyenet.h.
// Con -DEYENET_CVXIF las capas 1x1 usan el coprocesador edge_cvxif (dot8 / requant).
// Con -DEYENET_NPU las capas 1x1 van al acelerador desacoplado edge_npu (P2) y el resto sigue
// en la CPU o en edge_cvxif: P2 + P3 en el mismo detector.
//
// Capas (CHW, uint8, padding con ceros):
//   conv3 : 3x3, 1 canal de entrada (primera capa), stride 1/2
//   dw3   : 3x3 depthwise, stride 1/2
//   pw    : 1x1; la ultima capa deja los acumuladores int32 sin recuantizar
// requant: y = clamp((acc * M + 2^(sh-1)) >> sh, 0, 255)  (ReLU incluida)
#include "eyenet.h"
#include "eyenet_params.h"

#define A_BYTES (16 * 48 * 48)               // mayor activacion: salida de la capa 0
#define P_BYTES (16 * 50 * 50)               // mayor entrada con borde: capa 1 (16 x 48 x 48)

#ifdef EYENET_BUF_ADDR
// En Cheshire, en DRAM a una direccion fija (112 KB): no caben en la SPM
#define en_a   ((uint8_t *)(EYENET_BUF_ADDR))
#define en_b   ((uint8_t *)(EYENET_BUF_ADDR + 0x9000))
#define en_pad ((uint8_t *)(EYENET_BUF_ADDR + 0x12000))
#else
static uint8_t en_a[A_BYTES] __attribute__((aligned(8)));
static uint8_t en_b[A_BYTES] __attribute__((aligned(8)));
static uint8_t en_pad[P_BYTES] __attribute__((aligned(8)));
#endif

int eyenet_use_ref = 0;
uint64_t (*eyenet_clock)(void) = 0;

static inline uint8_t rq(int32_t acc, int32_t m, uint8_t sh) {
    int64_t v = ((int64_t)acc * m + ((int64_t)1 << (sh - 1))) >> sh;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static uint32_t en_checksum(const uint8_t *a, int n) {
    uint32_t s = 0;
    for (int i = 0; i < n; ++i) s += (uint32_t)a[i] * (uint32_t)(i % 251 + 1);
    return s;
}

// ------------------------------------------------------------- referencia
// Convolucion directa generica (cualquier tipo), con comprobacion de bordes
static void layer_ref(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y, int32_t *yout) {
    const int H = L->hin, Ho = L->hout, s = L->stride;
    const int k = L->type == EYENET_PW ? 1 : 3, p = k / 2;
    for (int o = 0; o < L->cout; ++o)
        for (int r = 0; r < Ho; ++r)
            for (int c = 0; c < Ho; ++c) {
                int32_t acc = L->b[o];
                int c0 = L->type == EYENET_DW3 ? o : 0;
                int c1 = L->type == EYENET_DW3 ? o + 1 : L->cin;
                for (int ci = c0; ci < c1; ++ci)
                    for (int ky = 0; ky < k; ++ky)
                        for (int kx = 0; kx < k; ++kx) {
                            int rr = r * s + ky - p, cc = c * s + kx - p;
                            if (rr < 0 || rr >= H || cc < 0 || cc >= H) continue;
                            int wi = L->type == EYENET_PW ? o * L->cin + ci
                                   : (L->type == EYENET_DW3 ? o * 9 : (o * L->cin + ci) * 9) + ky * 3 + kx;
                            acc += (int32_t)x[(ci * H + rr) * H + cc] * L->w[wi];
                        }
                if (L->m) y[(o * Ho + r) * Ho + c] = rq(acc, L->m[o], L->sh[o]);
                else yout[(o * Ho + r) * Ho + c] = acc;
            }
}

// ------------------------------------------------------------- optimizado
// copia C canales H x H a en_pad con un borde de ceros: (H + 2) x (H + 2)
static void pad_copy(const uint8_t *x, int C, int H) {
    const int PW = H + 2;
    for (int ci = 0; ci < C; ++ci) {
        uint8_t *p = en_pad + ci * PW * PW;
        for (int c = 0; c < PW; ++c) p[c] = 0, p[(PW - 1) * PW + c] = 0;
        for (int r = 0; r < H; ++r) {
            uint8_t *d = p + (r + 1) * PW;
            const uint8_t *s = x + (ci * H + r) * H;
            d[0] = 0;
            d[H + 1] = 0;
            for (int c = 0; c < H; ++c) d[c + 1] = s[c];
        }
    }
}

// 3x3 de un canal (padded) con 9 pesos -> salida Ho x Ho recuantizada
static void k3_channel(const uint8_t *p, int PW, int Ho, int s, const int8_t *k, int32_t bias,
                       int32_t m, uint8_t sh, uint8_t *y) {
    const int32_t w0 = k[0], w1 = k[1], w2 = k[2], w3 = k[3], w4 = k[4];
    const int32_t w5 = k[5], w6 = k[6], w7 = k[7], w8 = k[8];
    for (int r = 0; r < Ho; ++r) {
        const uint8_t *r0 = p + r * s * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        uint8_t *yr = y + r * Ho;
        if (s == 1) {                         // ventana deslizante: 3 cargas por pixel
            int32_t a0 = r0[0], a1 = r0[1], b0 = r1[0], b1 = r1[1], c0 = r2[0], c1 = r2[1];
            for (int c = 0; c < Ho; ++c) {
                int32_t a2 = r0[c + 2], b2 = r1[c + 2], c2 = r2[c + 2];
                int32_t acc = bias + w0 * a0 + w1 * a1 + w2 * a2 + w3 * b0 + w4 * b1 + w5 * b2
                            + w6 * c0 + w7 * c1 + w8 * c2;
                yr[c] = rq(acc, m, sh);
                a0 = a1; a1 = a2; b0 = b1; b1 = b2; c0 = c1; c1 = c2;
            }
        } else {                              // stride 2: la columna 2 de un pixel es la 0 del siguiente
            int32_t a0 = r0[0], b0 = r1[0], c0 = r2[0];
            for (int c = 0; c < Ho; ++c) {
                const int q = 2 * c;
                int32_t a1 = r0[q + 1], a2 = r0[q + 2];
                int32_t b1 = r1[q + 1], b2 = r1[q + 2];
                int32_t c1 = r2[q + 1], c2 = r2[q + 2];
                int32_t acc = bias + w0 * a0 + w1 * a1 + w2 * a2 + w3 * b0 + w4 * b1 + w5 * b2
                            + w6 * c0 + w7 * c1 + w8 * c2;
                yr[c] = rq(acc, m, sh);
                a0 = a2; b0 = b2; c0 = c2;
            }
        }
    }
}

static void layer_conv3(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y) {
    pad_copy(x, 1, L->hin);
    const int PW = L->hin + 2, Ho = L->hout;
    for (int o = 0; o < L->cout; ++o)
        k3_channel(en_pad, PW, Ho, L->stride, L->w + o * 9, L->b[o], L->m[o], L->sh[o],
                   y + o * Ho * Ho);
}

static void layer_dw3(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y) {
    pad_copy(x, L->cin, L->hin);
    const int PW = L->hin + 2, Ho = L->hout;
    for (int ch = 0; ch < L->cin; ++ch)
        k3_channel(en_pad + ch * PW * PW, PW, Ho, L->stride, L->w + ch * 9, L->b[ch], L->m[ch],
                   L->sh[ch], y + ch * Ho * Ho);
}

// 1x1: "output stationary", 4 canales de salida x 2 pixeles a la vez: cada peso cargado se
// usa 2 veces y cada pixel 4; los 8 acumuladores quedan en registros en todo el bucle de canales
static inline void pw_store(const eyenet_layer_t *L, int o, int i, int32_t s, uint8_t *y,
                            int32_t *yout, int HW) {
    if (L->m) y[o * HW + i] = rq(s, L->m[o], L->sh[o]);
    else yout[o * HW + i] = s;
}

static void layer_pw(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y, int32_t *yout) {
    const int C = L->cin, O = L->cout, HW = L->hin * L->hin;   // HW par (576, 144)
    int o = 0;
    for (; o + 4 <= O; o += 4) {
        const int8_t *w0 = L->w + o * C, *w1 = w0 + C, *w2 = w1 + C, *w3 = w2 + C;
        const int32_t b0 = L->b[o], b1 = L->b[o + 1], b2 = L->b[o + 2], b3 = L->b[o + 3];
        for (int i = 0; i < HW; i += 2) {
            int32_t s0 = b0, s1 = b1, s2 = b2, s3 = b3;
            int32_t t0 = b0, t1 = b1, t2 = b2, t3 = b3;
            const uint8_t *xp = x + i;
            for (int ci = 0; ci < C; ++ci, xp += HW) {
                int32_t u = xp[0], v = xp[1];
                int32_t k0 = w0[ci], k1 = w1[ci], k2 = w2[ci], k3 = w3[ci];
                s0 += k0 * u; s1 += k1 * u; s2 += k2 * u; s3 += k3 * u;
                t0 += k0 * v; t1 += k1 * v; t2 += k2 * v; t3 += k3 * v;
            }
            pw_store(L, o, i, s0, y, yout, HW);     pw_store(L, o, i + 1, t0, y, yout, HW);
            pw_store(L, o + 1, i, s1, y, yout, HW); pw_store(L, o + 1, i + 1, t1, y, yout, HW);
            pw_store(L, o + 2, i, s2, y, yout, HW); pw_store(L, o + 2, i + 1, t2, y, yout, HW);
            pw_store(L, o + 3, i, s3, y, yout, HW); pw_store(L, o + 3, i + 1, t3, y, yout, HW);
        }
    }
    for (; o < O; ++o) {                      // resto (la ultima capa tiene 3 salidas)
        const int8_t *wo = L->w + o * C;
        for (int i = 0; i < HW; ++i) {
            int32_t s = L->b[o];
            for (int ci = 0; ci < C; ++ci) s += wo[ci] * (int32_t)x[ci * HW + i];
            if (L->m) y[o * HW + i] = rq(s, L->m[o], L->sh[o]);
            else yout[o * HW + i] = s;
        }
    }
}

#ifdef EYENET_CVXIF
// ------------------------------------------------------------- 1x1 con edge_cvxif (P3)
// dot8 necesita 8 canales contiguos de un pixel: la entrada (CHW) se reordena a HWC en en_pad
// (libre durante las capas 1x1). Cada salida es sum_k dot8(x[pixel][8k..8k+7], w[o][8k..8k+7])
// + bias, y luego requant. La salida sigue en CHW, asi que el resto de capas no cambia.
// Requiere cin multiplo de 8 (16, 32, 64 en EyeNet).
#include "edge_cvxif.h"

// Los kernels siguientes ya estan escritos en el orden que conviene al CVA6 (medido en placa con
// cvxif_tput: carga -> uso 3 ciclos, dot8/requant -> uso 3 ciclos, store 3 ciclos, el resto 1/ciclo).
// GCC no conoce la latencia de las instrucciones .insn y, al reordenar, pega cada add a su dot8;
// por eso se desactiva su planificador de instrucciones en estas funciones.
#if defined(__GNUC__) && !defined(__clang__)
#define EDGE_KEEP_ORDER __attribute__((optimize("no-schedule-insns", "no-schedule-insns2")))
#else
#define EDGE_KEEP_ORDER
#endif

// bit 0: capas 1x1 con edge_cvxif, bit 1: capas 3x3 con edge_cvxif,
// bit 2: kernels B en 1x1, bit 3: kernels B en 3x3. Por defecto, lo mas rapido medido en placa:
// 1x1 con B (segmentados a mano) y 3x3 con A (orden del compilador).
int eyenet_use_cvxif = 7;
static uint64_t en_wbuf[64 * 64 / 8];        // pesos copiados aqui si no estan alineados a 8
static uint64_t en_rq[64];                   // operando rs2 de requant por canal de salida

// CHW -> HWC empaquetando 8 canales en cada palabra de 64 bits
static void pw_to_hwc(const uint8_t *x, uint64_t *xt, int C, int HW) {
    const int K = C / 8;
    for (int k = 0; k < K; ++k) {
        const uint8_t *p = x + 8 * k * HW;
        uint64_t *d = xt + k;
        for (int i = 0; i < HW; ++i, d += K)
            *d = (uint64_t)p[i] | (uint64_t)p[i + HW] << 8 | (uint64_t)p[i + 2 * HW] << 16 |
                 (uint64_t)p[i + 3 * HW] << 24 | (uint64_t)p[i + 4 * HW] << 32 |
                 (uint64_t)p[i + 5 * HW] << 40 | (uint64_t)p[i + 6 * HW] << 48 |
                 (uint64_t)p[i + 7 * HW] << 56;
    }
}

// ---- version A (paso 5, 128 ms): 8 pixeles, orden decidido por el compilador
#define EDGE_PA 8
static inline __attribute__((always_inline)) void pw_cvx_k_a(const eyenet_layer_t *L,
        const uint64_t *xt, const uint64_t *w, uint8_t *y, int32_t *yout, int HW, const int K) {
    const int O = L->cout;
    for (int o = 0; o < O; ++o) {
        uint64_t wv[8];
#pragma GCC unroll 8
        for (int k = 0; k < K; ++k) wv[k] = w[o * K + k];
        const int32_t b = L->b[o];
        for (int i = 0; i < HW; i += EDGE_PA) {
            const uint64_t *xp = xt + i * K;
            int64_t acc[EDGE_PA];
#pragma GCC unroll 8
            for (int j = 0; j < EDGE_PA; ++j) acc[j] = b;
#pragma GCC unroll 8
            for (int k = 0; k < K; ++k)
#pragma GCC unroll 8
                for (int j = 0; j < EDGE_PA; ++j) acc[j] += EDGE_DOT8(xp[j * K + k], wv[k]);
            if (L->m) {
                const uint64_t rq = en_rq[o];
                uint64_t pk = 0;
#pragma GCC unroll 8
                for (int j = 0; j < EDGE_PA; ++j) pk |= (uint64_t)EDGE_REQUANT(acc[j], rq) << (8 * j);
                *(uint64_t *)(y + o * HW + i) = pk;
            } else {
#pragma GCC unroll 8
                for (int j = 0; j < EDGE_PA; ++j) yout[o * HW + i + j] = (int32_t)acc[j];
            }
        }
    }
}

// ---- version B: segmentacion software a mano (cargas y dot8 volatile, orden fijo)
// K = cin / 8 constante en cada especializacion. Bucle por canal de salida y 4 pixeles a la vez
// (4 cadenas independientes; con 8 no caben en registros y GCC recurre a la pila), con segmentacion software sobre k:
//   paso k:  4 dot8 con las palabras ya cargadas | carga de las 8 palabras de k+1 y del peso k+1
//            | 4 sumas de los resultados de k (listos: hay >= 5 instrucciones entre medias)
// Los 4 bytes de salida (contiguos en CHW) se escriben con un solo sw.
#define EDGE_P 4
static inline __attribute__((always_inline)) void pw_cvx_k(const eyenet_layer_t *L,
        const uint64_t *xt, const uint64_t *w, uint8_t *y, int32_t *yout, int HW, const int K) {
    const int O = L->cout;
    for (int o = 0; o < O; ++o) {
        const uint64_t *wo = w + o * K;
        const int32_t b = L->b[o];
        const uint64_t rq = L->m ? en_rq[o] : 0;
        for (int i = 0; i < HW; i += EDGE_P) {
            const uint64_t *xp = xt + i * K;
            uint64_t xa[EDGE_P], wk = EDGE_LD64(wo);
            int64_t acc[EDGE_P], d[EDGE_P];
#pragma GCC unroll 8
            for (int j = 0; j < EDGE_P; ++j) xa[j] = EDGE_LD64(xp + j * K);
#pragma GCC unroll 8
            for (int j = 0; j < EDGE_P; ++j) acc[j] = b;
#pragma GCC unroll 8
            for (int k = 0; k < K; ++k) {
#pragma GCC unroll 8
                for (int j = 0; j < EDGE_P; ++j) d[j] = EDGE_DOT8_V(xa[j], wk);
                if (k + 1 < K) {
                    wk = EDGE_LD64(wo + k + 1);
#pragma GCC unroll 8
                    for (int j = 0; j < EDGE_P; ++j) xa[j] = EDGE_LD64(xp + j * K + k + 1);
                }
#pragma GCC unroll 8
                for (int j = 0; j < EDGE_P; ++j) acc[j] += d[j];
            }
            if (L->m) {
                uint64_t r[EDGE_P];
#pragma GCC unroll 8
                for (int j = 0; j < EDGE_P; ++j) r[j] = EDGE_REQUANT_W(acc[j], rq);
                *(uint32_t *)(y + o * HW + i) = (uint32_t)(r[0] | r[1] << 8 | r[2] << 16 | r[3] << 24);
            } else {
#pragma GCC unroll 8
                for (int j = 0; j < EDGE_P; ++j) yout[o * HW + i + j] = (int32_t)acc[j];
            }
        }
    }
}

static void layer_pw_cvxif(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y, int32_t *yout) {
    const int C = L->cin, O = L->cout, HW = L->hin * L->hin, K = C / 8;
    uint64_t *xt = (uint64_t *)en_pad;
    const uint64_t *w = (const uint64_t *)L->w;
    if ((uintptr_t)L->w & 7) {               // los pesos son int8_t: su alineacion no esta garantizada
        const uint8_t *s = (const uint8_t *)L->w;
        uint8_t *d = (uint8_t *)en_wbuf;
        for (int j = 0; j < O * C; ++j) d[j] = s[j];
        w = en_wbuf;
    }
    if (L->m)
        for (int o = 0; o < O; ++o) en_rq[o] = EDGE_RQ_OPS(L->m[o], L->sh[o]);
    pw_to_hwc(x, xt, C, HW);
    if (HW % EDGE_P) { layer_pw(L, x, y, yout); return; }   // (EyeNet: HW = 576 o 144)
    if (!(eyenet_use_cvxif & 4)) {                       // version A
        switch (K) {
            case 2: pw_cvx_k_a(L, xt, w, y, yout, HW, 2); return;
            case 4: pw_cvx_k_a(L, xt, w, y, yout, HW, 4); return;
            case 8: pw_cvx_k_a(L, xt, w, y, yout, HW, 8); return;
        }
    }
    switch (K) {
        case 2:  pw_cvx_k(L, xt, w, y, yout, HW, 2); break;
        case 4:  pw_cvx_k(L, xt, w, y, yout, HW, 4); break;
        case 8:  pw_cvx_k(L, xt, w, y, yout, HW, 8); break;
        default: layer_pw(L, x, y, yout); break;          // cin no multiplo de 8 o > 64
    }
}
// ------------------------------------------------------------- 3x3 con edge_cvxif (P3)
// Ventana 3x3 = 9 MAC = un dot8 (8 valores) + una multiplicacion escalar (el noveno).
// Los 8 valores van en una palabra en orden de COLUMNAS: [a0 b0 c0 | a1 b1 c1 | a2 b2], con a/b/c
// las tres filas; el noveno es c2. Asi, al deslizar la ventana una columna (stride 1) basta con
// v = (v >> 24) | c2 << 40 | a3 << 48 | b3 << 56: 3 cargas por pixel en vez de 9.
// Los pesos se reordenan igual: wv byte j = w[(j % 3) * 3 + j / 3], y w8 = w[8].
static inline uint64_t k3_pack_w(const int8_t *k) {
    uint64_t v = 0;
    for (int j = 0; j < 8; ++j) v |= (uint64_t)(uint8_t)k[(j % 3) * 3 + j / 3] << (8 * j);
    return v;
}

static inline uint64_t k3_col(const uint8_t *r0, const uint8_t *r1, const uint8_t *r2, int q) {
    return (uint64_t)r0[q] | (uint64_t)r1[q] << 8 | (uint64_t)r2[q] << 16;
}

// Un canal (dw3): salida Ho x Ho recuantizada. 4 pixeles de la fila por vuelta: las 4 ventanas
// salen de la misma palabra deslizante (solo operaciones de la ALU), y los 4 dot8, mul y requant
// son independientes. Los 4 bytes de salida se escriben con un solo sw (Ho multiplo de 4).
static EDGE_KEEP_ORDER void k3_channel_cvx(const uint8_t *p, int PW, int Ho, int s, uint64_t wv, int32_t w8,
                           int32_t bias, uint64_t rq, uint8_t *y) {
    for (int r = 0; r < Ho; ++r) {
        const uint8_t *r0 = p + r * s * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        uint8_t *yr = y + r * Ho;
        uint64_t v = k3_col(r0, r1, r2, 0) | k3_col(r0, r1, r2, 1) << 24 |
                     (uint64_t)r0[2] << 48 | (uint64_t)r1[2] << 56;
        for (int c = 0; c < Ho; c += 4) {
            uint64_t vv[4];
            int32_t c2[4];
            if (s == 1) {                    // primero todas las cargas del grupo, luego la ALU
                uint64_t a3[4], b3[4];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) {
                    c2[j] = r2[c + j + 2];
                    // la ultima vuelta lee r0/r1[Ho + 2] = primer byte de la fila siguiente (no se usa)
                    a3[j] = r0[c + j + 3];
                    b3[j] = r1[c + j + 3];
                }
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) {
                    vv[j] = v;
                    v = (v >> 24) | (uint64_t)c2[j] << 40 | a3[j] << 48 | b3[j] << 56;
                }
            } else {                         // stride 2: la columna 2 de un pixel es la 0 del siguiente
                uint64_t a3[4], b3[4], c3[4], a4[4], b4[4];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) {
                    const int q = 2 * (c + j);
                    c2[j] = r2[q + 2];
                    a3[j] = r0[q + 3]; b3[j] = r1[q + 3]; c3[j] = r2[q + 3];
                    a4[j] = r0[q + 4]; b4[j] = r1[q + 4];
                }
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) {
                    vv[j] = v;
                    v = (v >> 48) | (uint64_t)c2[j] << 16 | a3[j] << 24 | b3[j] << 32 | c3[j] << 40 |
                        a4[j] << 48 | b4[j] << 56;
                }
            }
            int64_t acc[4], m9[4];
            uint64_t q8[4];
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) acc[j] = EDGE_DOT8_V(vv[j], wv);   // 4 dot8 seguidos
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) m9[j] = bias + w8 * c2[j];           // mientras tanto
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) acc[j] += m9[j];
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) q8[j] = EDGE_REQUANT_W(acc[j], rq); // 4 requant seguidos
            *(uint32_t *)(yr + c) = (uint32_t)(q8[0] | q8[1] << 8 | q8[2] << 16 | q8[3] << 24);
        }
    }
}

static void k3_channel_cvx_a(const uint8_t *p, int PW, int Ho, int s, uint64_t wv, int32_t w8,
                           int32_t bias, uint64_t rq, uint8_t *y) {
    for (int r = 0; r < Ho; ++r) {
        const uint8_t *r0 = p + r * s * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        uint8_t *yr = y + r * Ho;
        uint64_t v = k3_col(r0, r1, r2, 0) | k3_col(r0, r1, r2, 1) << 24 |
                     (uint64_t)r0[2] << 48 | (uint64_t)r1[2] << 56;
        for (int c = 0; c < Ho; c += 4) {
            uint64_t vv[4];
            int32_t c2[4];
            if (s == 1) {
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) {
                    const int q = c + j;
                    vv[j] = v;
                    c2[j] = r2[q + 2];
                    // la ultima vuelta lee r0/r1[Ho + 2] = primer byte de la fila siguiente (no se usa)
                    v = (v >> 24) | (uint64_t)c2[j] << 40 | (uint64_t)r0[q + 3] << 48 | (uint64_t)r1[q + 3] << 56;
                }
            } else {                         // stride 2: la columna 2 de un pixel es la 0 del siguiente
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) {
                    const int q = 2 * (c + j);
                    vv[j] = v;
                    c2[j] = r2[q + 2];
                    v = (v >> 48) | (uint64_t)c2[j] << 16 | k3_col(r0, r1, r2, q + 3) << 24 |
                        (uint64_t)r0[q + 4] << 48 | (uint64_t)r1[q + 4] << 56;
                }
            }
            int64_t acc[4];
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) acc[j] = EDGE_DOT8(vv[j], wv);
            uint32_t pk = 0;
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j)
                pk |= (uint32_t)EDGE_REQUANT(acc[j] + bias + w8 * c2[j], rq) << (8 * j);
            *(uint32_t *)(yr + c) = pk;
        }
    }
}

static void layer_dw3_cvxif(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y) {
    if (L->hout % 4) { layer_dw3(L, x, y); return; }   // (EyeNet: Ho = 24 o 12)
    pad_copy(x, L->cin, L->hin);
    const int PW = L->hin + 2, Ho = L->hout;
    for (int ch = 0; ch < L->cin; ++ch) {
        const int8_t *k = L->w + ch * 9;
        (eyenet_use_cvxif & 8 ? k3_channel_cvx : k3_channel_cvx_a)(en_pad + ch * PW * PW, PW, Ho,
            L->stride, k3_pack_w(k), k[8], L->b[ch], EDGE_RQ_OPS(L->m[ch], L->sh[ch]), y + ch * Ho * Ho);
    }
}

// Primera capa (1 canal de entrada, O de salida): la ventana se empaqueta una vez por pixel
// y se reutiliza para los O canales de salida (O dot8 + O mul por pixel)
static __attribute__((noinline)) void conv3_rows_a(const eyenet_layer_t *L, uint8_t *y, int PW, int Ho, int s, int O, int HoHo,
                         const uint64_t *wv, const int32_t *w8) {
    for (int r = 0; r < Ho; ++r) {
        const uint8_t *r0 = en_pad + r * s * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        for (int c = 0; c < Ho; c += 4) {    // 4 ventanas en registros, reutilizadas en los O canales
            uint64_t v[4];
            int32_t c2[4];
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) {
                const int q = s * (c + j);
                v[j] = k3_col(r0, r1, r2, q) | k3_col(r0, r1, r2, q + 1) << 24 |
                       (uint64_t)r0[q + 2] << 48 | (uint64_t)r1[q + 2] << 56;
                c2[j] = r2[q + 2];
            }
            uint8_t *yp = y + r * Ho + c;
            for (int o = 0; o < O; ++o, yp += HoHo) {
                const uint64_t wo = wv[o], rq = en_rq[o];
                const int32_t b = L->b[o], k8 = w8[o];
                int64_t acc[4];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) acc[j] = EDGE_DOT8(v[j], wo);
                uint32_t pk = 0;
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j)
                    pk |= (uint32_t)EDGE_REQUANT(acc[j] + b + k8 * c2[j], rq) << (8 * j);
                *(uint32_t *)yp = pk;
            }
        }
    }
}

static EDGE_KEEP_ORDER void layer_conv3_cvxif(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y) {
    if (L->hout % 4) { layer_conv3(L, x, y); return; }   // (EyeNet: Ho = 48)
    pad_copy(x, 1, L->hin);
    const int PW = L->hin + 2, Ho = L->hout, s = L->stride, O = L->cout, HoHo = Ho * Ho;
    uint64_t *wv = en_wbuf;
    int32_t w8[64];
    for (int o = 0; o < O; ++o) {
        wv[o] = k3_pack_w(L->w + o * 9);
        w8[o] = L->w[o * 9 + 8];
        en_rq[o] = EDGE_RQ_OPS(L->m[o], L->sh[o]);
    }
    if (!(eyenet_use_cvxif & 8)) { conv3_rows_a(L, y, PW, Ho, s, O, HoHo, wv, w8); return; }
    for (int r = 0; r < Ho; ++r) {
        const uint8_t *r0 = en_pad + r * s * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        for (int c = 0; c < Ho; c += 4) {    // 4 ventanas en registros, reutilizadas en los O canales
            uint64_t v[4];
            int32_t c2[4];
#pragma GCC unroll 4
            for (int j = 0; j < 4; ++j) {
                const int q = s * (c + j);
                v[j] = k3_col(r0, r1, r2, q) | k3_col(r0, r1, r2, q + 1) << 24 |
                       (uint64_t)r0[q + 2] << 48 | (uint64_t)r1[q + 2] << 56;
                c2[j] = r2[q + 2];
            }
            uint8_t *yp = y + r * Ho + c;
            uint64_t wo = wv[0], rq = en_rq[0];                  // parametros del canal, adelantados
            int32_t b = L->b[0], k8 = w8[0];
            for (int o = 0; o < O; ++o, yp += HoHo) {
                int64_t acc[4], m9[4];
                uint64_t q8[4];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) acc[j] = EDGE_DOT8_V(v[j], wo);
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) m9[j] = b + k8 * c2[j];
                const uint64_t rqo = rq;
                if (o + 1 < O) wo = wv[o + 1], rq = en_rq[o + 1], b = L->b[o + 1], k8 = w8[o + 1];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) acc[j] += m9[j];
#pragma GCC unroll 4
                for (int j = 0; j < 4; ++j) q8[j] = EDGE_REQUANT_W(acc[j], rqo);
                *(uint32_t *)yp = (uint32_t)(q8[0] | q8[1] << 8 | q8[2] << 16 | q8[3] << 24);
            }
        }
    }
}
#endif


#ifdef EYENET_NPU
// ------------------------------------------------------------- 1x1 con edge_npu (P2)
// La entrada CHW ya es X [C][P] (P = hin*hin), y la salida que escribe el acelerador es Y [O][P]
// en CHW: no hay que reordenar nada. Los pesos se trasponen a [C][O8] y {b, M, sh} se empaquetan
// una sola vez (eyenet_npu_init). La ultima capa (m == NULL) sale en int32.
#include "edge_npu.h"

int eyenet_use_npu = 1;                      // 1: capas 1x1 en edge_npu si esta presente
int eyenet_npu_errors = 0;                   // trabajos con error AXI (se repiten en la CPU)
static int en_npu_state = 0;                 // 0: sin iniciar, 1: listo, -1: no hay acelerador
static int en_npu_n = 0;                     // capas 1x1 que van a la NPU
static int8_t   en_npu_w[16384] __attribute__((aligned(64)));   // pesos [C][O8] de todas las 1x1
static uint64_t en_npu_pr[512]  __attribute__((aligned(64)));   // {sh, M, b} [O8] de todas
static uint64_t en_npu_y32[1024];            // salida int32 si 'out' no esta alineado a 8
static const int8_t   *en_npu_lw[EYENET_NLAYERS];               // NULL: la capa no va a la NPU
static const uint64_t *en_npu_lp[EYENET_NLAYERS];

static int npu_layer_fits(const eyenet_layer_t *L) {
    const unsigned C = L->cin, O = L->cout, P = L->hin * L->hin, O8 = npu_o8(O);
    if (L->type != EYENET_PW || L->hin != L->hout || P % 8 || C > 255 || O > 255) return 0;
    if (C * P / 8 > 4096 || C * O8 / 8 > 512 || O8 > 64) return 0;
    if (L->m) {
        if (O * P / 8 > 4096) return 0;
        for (unsigned o = 0; o < O; ++o)
            if (L->m[o] < 0 || L->m[o] > 0xFFFF || L->sh[o] > 63) return 0;
    } else if (O * P / 2 > 4096 || O * P > 2 * sizeof en_npu_y32 / sizeof(uint64_t)) return 0;
    return 1;
}

// Prepara todas las capas 1x1 (una vez). Devuelve el numero de capas que iran a la NPU.
int eyenet_npu_init(void) {
    if (en_npu_state) return en_npu_state > 0 ? en_npu_n : 0;
    if (!npu_present()) { en_npu_state = -1; return 0; }
    unsigned wo = 0, po = 0;
    int n = 0;
    for (int i = 0; i < EYENET_NLAYERS; ++i) {
        const eyenet_layer_t *L = &EYENET_LAYERS[i];
        en_npu_lw[i] = 0;
        if (!npu_layer_fits(L)) continue;
        const unsigned O8 = npu_o8(L->cout), wbytes = L->cin * O8;
        if (wo + wbytes > sizeof en_npu_w || po + O8 > sizeof en_npu_pr / 8) continue;
        static int32_t sh32[64], m32[64];
        for (unsigned o = 0; o < L->cout; ++o) {
            m32[o] = L->m ? L->m[o] : 0;
            sh32[o] = L->m ? L->sh[o] : 0;
        }
        npu_pack_layer(L->w, L->b, m32, sh32, L->cin, L->cout, en_npu_w + wo, en_npu_pr + po);
        en_npu_lw[i] = en_npu_w + wo;
        en_npu_lp[i] = en_npu_pr + po;
        wo += (wbytes + 63) & ~63u;              // cada capa alineada a 64 B
        po += O8;
        ++n;
    }
    en_npu_state = 1;
    en_npu_n = n;
    return n;
}

static void layer_pw_cpu(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y, int32_t *yout);

static void layer_pw_npu(int i, const eyenet_layer_t *L, const uint8_t *x, uint8_t *y, int32_t *yout) {
    const unsigned P = L->hin * L->hin;
    int32_t r;
    if (L->m) {
        r = npu_run(x, en_npu_lw[i], en_npu_lp[i], y, L->cin, L->cout, P, 0);
    } else if (((uintptr_t)yout & 7) == 0) {
        r = npu_run(x, en_npu_lw[i], en_npu_lp[i], yout, L->cin, L->cout, P, 1);
    } else {                                     // salida int32 a un buffer alineado y copia
        r = npu_run(x, en_npu_lw[i], en_npu_lp[i], en_npu_y32, L->cin, L->cout, P, 1);
        const int32_t *s = (const int32_t *)en_npu_y32;
        for (unsigned j = 0; j < L->cout * P; ++j) yout[j] = s[j];
    }
    if (r < 0) {                                 // error AXI: se repite en la CPU
        ++eyenet_npu_errors;
        layer_pw_cpu(L, x, y, yout);
    }
}
#endif

// 1x1 en la CPU (con edge_cvxif si esta activo): tambien es la ruta de respaldo de la NPU
static __attribute__((unused)) void layer_pw_cpu(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y, int32_t *yout) {
#ifdef EYENET_CVXIF
    if ((eyenet_use_cvxif & 1) && L->cin % 8 == 0 && L->cin <= 64) { layer_pw_cvxif(L, x, y, yout); return; }
#endif
    layer_pw(L, x, y, yout);
}

void eyenet_run(const uint8_t *in, int32_t *out, eyenet_trace_t *t) {
    const uint8_t *x = in;
    uint8_t *bufs[2] = {en_a, en_b};
    for (int i = 0; i < EYENET_NLAYERS; ++i) {
        const eyenet_layer_t *L = &EYENET_LAYERS[i];
        uint8_t *y = bufs[i & 1];
        uint64_t t0 = (t && eyenet_clock) ? eyenet_clock() : 0;
        if (eyenet_use_ref) layer_ref(L, x, y, out);
#ifdef EYENET_NPU
        else if (eyenet_use_npu && L->type == EYENET_PW && eyenet_npu_init() && en_npu_lw[i])
            layer_pw_npu(i, L, x, y, out);
#endif
#ifdef EYENET_CVXIF
        else if ((eyenet_use_cvxif & 2) && L->type == EYENET_CONV3 && L->cin == 1 && L->cout <= 64)
            layer_conv3_cvxif(L, x, y);
        else if ((eyenet_use_cvxif & 2) && L->type == EYENET_DW3) layer_dw3_cvxif(L, x, y);
        else if ((eyenet_use_cvxif & 1) && L->type == EYENET_PW && L->cin % 8 == 0 && L->cin <= 64)
            layer_pw_cvxif(L, x, y, out);
#endif
        else if (L->type == EYENET_CONV3) layer_conv3(L, x, y);
        else if (L->type == EYENET_DW3) layer_dw3(L, x, y);
        else layer_pw(L, x, y, out);
        if (t && eyenet_clock && i < 16) t->cyc[i] = eyenet_clock() - t0;
        if (t && L->m && i < 16) t->ck[i] = en_checksum(y, L->cout * L->hout * L->hout);
        x = y;
    }
}

// ------------------------------------------------------------ decodificacion
static float sigmoid(float v) {               // sin libm: exp por cuadrados (error < 0.1 %)
    if (v > 20.0f) v = 20.0f;
    if (v < -20.0f) v = -20.0f;
    float y = -v / 256.0f;
    float e = 1.0f + y * (1.0f + y * (0.5f + y * (1.0f / 6.0f)));
    for (int i = 0; i < 8; ++i) e *= e;
    return 1.0f / (1.0f + e);
}

int eyenet_decode(const int32_t *out, eyenet_det_t *d, int max_det) {
    const int G = EYENET_GRID;
    const int32_t *heat = out, *dx = out + G * G, *dy = out + 2 * G * G;
    int n = 0;
    for (int y = 0; y < G; ++y)
        for (int x = 0; x < G; ++x) {
            int32_t v = heat[y * G + x];
            if (v < EYENET_HEAT_ACC_THR) continue;
            int peak = 1;                     // maximo local 3x3 (empates incluidos, como decode)
            for (int yy = y - 1; yy <= y + 1 && peak; ++yy)
                for (int xx = x - 1; xx <= x + 1; ++xx)
                    if (yy >= 0 && yy < G && xx >= 0 && xx < G && heat[yy * G + xx] > v) {
                        peak = 0;
                        break;
                    }
            if (!peak || n >= max_det) continue;
            d[n].x = (x + sigmoid(dx[y * G + x] * EYENET_OUT_SCALE[1])) * EYENET_CELL;
            d[n].y = (y + sigmoid(dy[y * G + x] * EYENET_OUT_SCALE[2])) * EYENET_CELL;
            d[n].score = sigmoid(v * EYENET_OUT_SCALE[0]);
            ++n;
        }
    return n;
}

int eyenet_pick_pair(const eyenet_det_t *d, int n, eyenet_det_t e[2]) {
    float best = -1.0f;
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j) {
            float ddx = d[j].x - d[i].x, ddy = d[j].y - d[i].y;
            float d2 = ddx * ddx + ddy * ddy;
            if (d2 < 8.0f * 8.0f || d2 > 32.0f * 32.0f) continue;
            if (ddy * ddy > 0.35f * 0.35f * d2) continue;
            float s = d[i].score + d[j].score;
            if (s > best) {
                best = s;
                int l = d[i].x <= d[j].x ? i : j;   // e[0] = ojo de la izquierda de la imagen
                e[0] = d[l];
                e[1] = d[l == i ? j : i];
            }
        }
    return best >= 0.0f;
}
