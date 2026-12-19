// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Remuestreo de imagenes gris uint8 identico al de Pillow (PIL Image.resize, 8 bits):
// filtro separable (primero horizontal, luego vertical), coeficientes normalizados en coma fija
// de 22 bits y redondeo como libImaging/Resample.c. Asi el preprocesado en Cheshire da los
// mismos pixeles que eye_strip.py (to_96 y crop_strip) usados al entrenar y validar.
//
//   rs_resize(src, sw, sh, stride, x0, y0, w, h, dst, dw, dh, filtro)
//     remuestrea la region [x0, x0+w) x [y0, y0+h) de src a dw x dh
//     (equivale en PIL a img.crop((x0, y0, x0+w, y0+h)).resize((dw, dh), filtro))
#include <stdint.h>

#define RS_BILINEAR 0
#define RS_BOX 1
#define RS_PREC 22                     // PRECISION_BITS = 32 - 8 - 2
#define RS_MAX_OUT 320
#define RS_MAX_TAPS 16

typedef struct {
    int16_t xmin[RS_MAX_OUT], n[RS_MAX_OUT];
    int32_t k[RS_MAX_OUT][RS_MAX_TAPS];
} rs_coeffs_t;

static double rs_filter(int f, double x) {
    if (f == RS_BOX) return (x > -0.5 && x <= 0.5) ? 1.0 : 0.0;
    if (x < 0.0) x = -x;
    return x < 1.0 ? 1.0 - x : 0.0;
}

// Coeficientes de un eje: in_size pixeles de entrada -> out_size de salida (precompute_coeffs)
static int rs_coeffs(int in_size, int out_size, int f, rs_coeffs_t *c) {
    double scale = (double)in_size / out_size;
    double filterscale = scale < 1.0 ? 1.0 : scale;
    double support = (f == RS_BOX ? 0.5 : 1.0) * filterscale;
    double ss = 1.0 / filterscale;
    double kd[RS_MAX_TAPS];
    if (out_size > RS_MAX_OUT) return -1;
    for (int xx = 0; xx < out_size; ++xx) {
        double center = (xx + 0.5) * scale;
        int xmin = (int)(center - support + 0.5);
        if (xmin < 0) xmin = 0;
        int xmax = (int)(center + support + 0.5);
        if (xmax > in_size) xmax = in_size;
        xmax -= xmin;
        if (xmax > RS_MAX_TAPS) return -2;
        double ww = 0.0;
        for (int x = 0; x < xmax; ++x) {
            double w = rs_filter(f, (x + xmin - center + 0.5) * ss);
            kd[x] = w;
            ww += w;
        }
        for (int x = 0; x < xmax; ++x) {
            double k = ww != 0.0 ? kd[x] / ww : 0.0;
            c->k[xx][x] = (int32_t)(k < 0 ? k * (1 << RS_PREC) - 0.5 : k * (1 << RS_PREC) + 0.5);
        }
        c->xmin[xx] = (int16_t)xmin;
        c->n[xx] = (int16_t)xmax;
    }
    return 0;
}

static inline uint8_t rs_clip8(int32_t v) {
    v >>= RS_PREC;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static rs_coeffs_t rs_ch, rs_cv;
static uint8_t rs_tmp[240 * 320];       // pasada horizontal: h filas x dw columnas

// Pillow: si solo cambia un eje hace solo esa pasada; si cambian los dos, horizontal primero
// sobre las filas que necesita la vertical, y luego vertical.
static int rs_resize(const uint8_t *src, int stride, int x0, int y0, int w, int h,
                     uint8_t *dst, int dw, int dh, int f) {
    int need_h = dw != w, need_v = dh != h;
    if (need_h && rs_coeffs(w, dw, f, &rs_ch)) return -1;
    if (need_v && rs_coeffs(h, dh, f, &rs_cv)) return -1;
    // filas de entrada que usa la pasada vertical
    int ybox0 = 0, ybox1 = h;
    if (need_v) {
        ybox0 = rs_cv.xmin[0];
        ybox1 = rs_cv.xmin[dh - 1] + rs_cv.n[dh - 1];
    }
    const uint8_t *hsrc;
    int hstride;
    // Mismas sumas enteras que antes (resultado identico bit a bit), pero con el numero de
    // coeficientes desenrollado (2..6, el caso tipico) y la pasada vertical recorriendo las filas
    // de forma contigua: el CVA6 ejecuta en orden y las cargas tardan 3 ciclos en estar listas.
    if (need_h) {
        if ((ybox1 - ybox0) * dw > (int)sizeof(rs_tmp)) return -2;
        for (int y = ybox0; y < ybox1; ++y) {
            const uint8_t *row = src + (y0 + y) * stride + x0;
            uint8_t *o = rs_tmp + (y - ybox0) * dw;
            for (int xx = 0; xx < dw; ++xx) {
                int32_t s = 1 << (RS_PREC - 1);
                const int32_t *k = rs_ch.k[xx];
                const uint8_t *p = row + rs_ch.xmin[xx];
                switch (rs_ch.n[xx]) {
                case 2: s += p[0] * k[0] + p[1] * k[1]; break;
                case 3: s += p[0] * k[0] + p[1] * k[1] + p[2] * k[2]; break;
                case 4: s += p[0] * k[0] + p[1] * k[1] + p[2] * k[2] + p[3] * k[3]; break;
                case 5: s += p[0] * k[0] + p[1] * k[1] + p[2] * k[2] + p[3] * k[3] + p[4] * k[4]; break;
                case 6: s += p[0] * k[0] + p[1] * k[1] + p[2] * k[2] + p[3] * k[3] + p[4] * k[4] + p[5] * k[5]; break;
                default: for (int t = 0; t < rs_ch.n[xx]; ++t) s += p[t] * k[t];
                }
                o[xx] = rs_clip8(s);
            }
        }
        hsrc = rs_tmp - ybox0 * dw;          // fila y de la region -> hsrc + y*dw
        hstride = dw;
    } else {
        hsrc = src + y0 * stride + x0;
        hstride = stride;
    }
    if (need_v) {
        for (int yy = 0; yy < dh; ++yy) {
            const int32_t *k = rs_cv.k[yy];
            const int n = rs_cv.n[yy];
            const uint8_t *r = hsrc + rs_cv.xmin[yy] * hstride;
            uint8_t *d = dst + yy * dw;
            const int32_t h0 = 1 << (RS_PREC - 1);
            if (n == 4) {
                const uint8_t *r1 = r + hstride, *r2 = r1 + hstride, *r3 = r2 + hstride;
                const int32_t k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3];
                for (int xx = 0; xx < dw; ++xx)
                    d[xx] = rs_clip8(h0 + r[xx] * k0 + r1[xx] * k1 + r2[xx] * k2 + r3[xx] * k3);
            } else if (n == 3) {
                const uint8_t *r1 = r + hstride, *r2 = r1 + hstride;
                const int32_t k0 = k[0], k1 = k[1], k2 = k[2];
                for (int xx = 0; xx < dw; ++xx)
                    d[xx] = rs_clip8(h0 + r[xx] * k0 + r1[xx] * k1 + r2[xx] * k2);
            } else if (n == 2) {
                const uint8_t *r1 = r + hstride;
                const int32_t k0 = k[0], k1 = k[1];
                for (int xx = 0; xx < dw; ++xx) d[xx] = rs_clip8(h0 + r[xx] * k0 + r1[xx] * k1);
            } else {
                for (int xx = 0; xx < dw; ++xx) {
                    int32_t s = h0;
                    for (int t = 0; t < n; ++t) s += r[t * hstride + xx] * k[t];
                    d[xx] = rs_clip8(s);
                }
            }
        }
    } else {
        for (int yy = 0; yy < dh; ++yy)
            for (int xx = 0; xx < dw; ++xx) dst[yy * dw + xx] = hsrc[yy * hstride + xx];
    }
    return 0;
}

// ------------------------------------------------------------------ preprocesado
// Igual que eye_strip.py. Camara 320x240 gris.
#define PRE_W 320
#define PRE_H 240
static uint8_t pre_half[(PRE_W / 2) * (PRE_H / 2)];

// to_96: 1/2 (bilinear) -> recorte cuadrado central -> 96x96 (bilinear)
// back: (x96, y96) -> pixel de la imagen original = ((x * k + l) * 2, (y * k + t) * 2)
typedef struct { float k, l, t; } pre_map_t;

static int pre_to96(const uint8_t *gray, uint8_t *out96, pre_map_t *map) {
    const int hw = PRE_W / 2, hh = PRE_H / 2;
    if (rs_resize(gray, PRE_W, 0, 0, PRE_W, PRE_H, pre_half, hw, hh, RS_BILINEAR)) return -1;
    int s = hw < hh ? hw : hh, l = (hw - s) / 2, t = (hh - s) / 2;
    if (rs_resize(pre_half, hw, l, t, s, s, out96, 96, 96, RS_BILINEAR)) return -2;
    map->k = s / 96.0f; map->l = (float)l; map->t = (float)t;
    return 0;
}

static void pre_back(const pre_map_t *m, float x, float y, float *ox, float *oy) {
    *ox = (x * m->k + m->l) * 2.0f;
    *oy = (y * m->k + m->t) * 2.0f;
}

// round() de Python: al par en los empates
static int pre_round(double v) {
    double f = (double)(long)v;
    if (f > v) f -= 1.0;                       // floor
    double r = v - f;
    long i = (long)f;
    if (r > 0.5 || (r == 0.5 && (i & 1))) ++i;
    return (int)i;
}

// Franja de ojos 64x32 (strip_box + crop_strip). e1, e2 en pixeles de la imagen original.
// Devuelve 0 si la franja es valida y deja la caja en box[4] (x0, y0, x1, y1).
#define STRIP_HALF_W 1.197
#define STRIP_UP 0.672
#define STRIP_DOWN 0.524
static int pre_strip(const uint8_t *gray, float ax, float ay, float bx, float by,
                     uint8_t *out, int box[4]) {
    if (bx < ax || (bx == ax && by < ay)) { float t = ax; ax = bx; bx = t; t = ay; ay = by; by = t; }
    double dx = bx - ax, dy = by - ay;
    double d2 = dx * dx + dy * dy, d = d2;
    if (d2 > 0) {                              // sqrt sin libm (Newton)
        d = d2 > 1 ? d2 / 2 : 1;
        for (int i = 0; i < 30; ++i) d = 0.5 * (d + d2 / d);
    }
    double mx = (ax + bx) / 2, my = (ay + by) / 2;
    int x0 = pre_round(mx - STRIP_HALF_W * d), y0 = pre_round(my - STRIP_UP * d);
    int x1 = pre_round(mx + STRIP_HALF_W * d), y1 = pre_round(my + STRIP_DOWN * d);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > PRE_W) x1 = PRE_W;
    if (y1 > PRE_H) y1 = PRE_H;
    box[0] = x0; box[1] = y0; box[2] = x1; box[3] = y1;
    if (x1 - x0 < 8 || y1 - y0 < 8) return -1;
    return rs_resize(gray, PRE_W, x0, y0, x1 - x0, y1 - y0, out, 64, 32, RS_BOX) ? -2 : 0;
}
