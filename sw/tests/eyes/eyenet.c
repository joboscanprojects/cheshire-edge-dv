// Detector EyeNet INT8 en C entero. Ver eyenet.h.
// Con -DEYENET_CVXIF las capas 1x1 usan el coprocesador edge_cvxif (dot8 / requant).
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

int eyenet_use_cvxif = 3;                    // bit 0: capas 1x1, bit 1: capas 3x3 (conv3 / dw3)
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

// K = cin / 8 constante en cada especializacion: las K palabras del pixel quedan en registros
static inline __attribute__((always_inline)) void pw_cvx_k(const eyenet_layer_t *L,
        const uint64_t *xt, const uint64_t *w, uint8_t *y, int32_t *yout, int HW, const int K) {
    const int O = L->cout;
    for (int i = 0; i < HW; ++i) {
        uint64_t xv[8];
        for (int k = 0; k < K; ++k) xv[k] = xt[i * K + k];
        const uint64_t *wr = w;
        if (L->m) {                          // capas intermedias: requant -> uint8
            for (int o = 0; o < O; ++o, wr += K) {
                int64_t acc = L->b[o];
                for (int k = 0; k < K; ++k) acc += EDGE_DOT8(xv[k], wr[k]);
                y[o * HW + i] = EDGE_REQUANT(acc, en_rq[o]);
            }
        } else {                             // ultima capa: acumuladores int32
            for (int o = 0; o < O; ++o, wr += K) {
                int64_t acc = L->b[o];
                for (int k = 0; k < K; ++k) acc += EDGE_DOT8(xv[k], wr[k]);
                yout[o * HW + i] = (int32_t)acc;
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

// Un canal (dw3): salida Ho x Ho recuantizada
static void k3_channel_cvx(const uint8_t *p, int PW, int Ho, int s, uint64_t wv, int32_t w8,
                           int32_t bias, uint64_t rq, uint8_t *y) {
    for (int r = 0; r < Ho; ++r) {
        const uint8_t *r0 = p + r * s * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        uint8_t *yr = y + r * Ho;
        uint64_t v = k3_col(r0, r1, r2, 0) | k3_col(r0, r1, r2, 1) << 24 |
                     (uint64_t)r0[2] << 48 | (uint64_t)r1[2] << 56;
        if (s == 1) {
            for (int c = 0; c < Ho; ++c) {
                int32_t c2 = r2[c + 2];
                int64_t acc = bias + EDGE_DOT8(v, wv) + w8 * c2;
                yr[c] = EDGE_REQUANT(acc, rq);
                // la ultima vuelta lee r0/r1[Ho + 2] = primer byte de la fila siguiente (no se usa)
                v = (v >> 24) | (uint64_t)c2 << 40 | (uint64_t)r0[c + 3] << 48 | (uint64_t)r1[c + 3] << 56;
            }
        } else {                             // stride 2: la columna 2 de un pixel es la 0 del siguiente
            for (int c = 0; c < Ho; ++c) {
                const int q = 2 * c;
                int32_t c2 = r2[q + 2];
                int64_t acc = bias + EDGE_DOT8(v, wv) + w8 * c2;
                yr[c] = EDGE_REQUANT(acc, rq);
                v = (v >> 48) | (uint64_t)c2 << 16 | k3_col(r0, r1, r2, q + 3) << 24 |
                    (uint64_t)r0[q + 4] << 48 | (uint64_t)r1[q + 4] << 56;
            }
        }
    }
}

static void layer_dw3_cvxif(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y) {
    pad_copy(x, L->cin, L->hin);
    const int PW = L->hin + 2, Ho = L->hout;
    for (int ch = 0; ch < L->cin; ++ch) {
        const int8_t *k = L->w + ch * 9;
        k3_channel_cvx(en_pad + ch * PW * PW, PW, Ho, L->stride, k3_pack_w(k), k[8], L->b[ch],
                       EDGE_RQ_OPS(L->m[ch], L->sh[ch]), y + ch * Ho * Ho);
    }
}

// Primera capa (1 canal de entrada, O de salida): la ventana se empaqueta una vez por pixel
// y se reutiliza para los O canales de salida (O dot8 + O mul por pixel)
static void layer_conv3_cvxif(const eyenet_layer_t *L, const uint8_t *x, uint8_t *y) {
    pad_copy(x, 1, L->hin);
    const int PW = L->hin + 2, Ho = L->hout, s = L->stride, O = L->cout, HoHo = Ho * Ho;
    uint64_t *wv = en_wbuf;
    int32_t w8[64];
    for (int o = 0; o < O; ++o) {
        wv[o] = k3_pack_w(L->w + o * 9);
        w8[o] = L->w[o * 9 + 8];
        en_rq[o] = EDGE_RQ_OPS(L->m[o], L->sh[o]);
    }
    for (int r = 0; r < Ho; ++r) {
        const uint8_t *r0 = en_pad + r * s * PW, *r1 = r0 + PW, *r2 = r1 + PW;
        for (int c = 0; c < Ho; ++c) {
            const int q = s * c;
            uint64_t v = k3_col(r0, r1, r2, q) | k3_col(r0, r1, r2, q + 1) << 24 |
                         (uint64_t)r0[q + 2] << 48 | (uint64_t)r1[q + 2] << 56;
            int32_t c2 = r2[q + 2];
            uint8_t *yp = y + r * Ho + c;
            for (int o = 0; o < O; ++o, yp += HoHo) {
                int64_t acc = L->b[o] + EDGE_DOT8(v, wv[o]) + w8[o] * c2;
                *yp = EDGE_REQUANT(acc, en_rq[o]);
            }
        }
    }
}
#endif

void eyenet_run(const uint8_t *in, int32_t *out, eyenet_trace_t *t) {
    const uint8_t *x = in;
    uint8_t *bufs[2] = {en_a, en_b};
    for (int i = 0; i < EYENET_NLAYERS; ++i) {
        const eyenet_layer_t *L = &EYENET_LAYERS[i];
        uint8_t *y = bufs[i & 1];
        uint64_t t0 = (t && eyenet_clock) ? eyenet_clock() : 0;
        if (eyenet_use_ref) layer_ref(L, x, y, out);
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
